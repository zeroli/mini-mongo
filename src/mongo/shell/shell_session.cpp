#include "mongo/shell/shell_session.h"

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/bson/json.h"
#include "mongo/db/catalog/collection_catalog.h"
#include "mongo/db/catalog/create_collection.h"
#include "mongo/db/catalog/create_indexes.h"
#include "mongo/db/dbhelpers.h"
#include "mongo/db/ops/write_ops.h"
#include "mongo/db/pipeline/pipeline.h"
#include "mongo/db/query/find.h"
#include "mongo/db/query/get_executor.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

// mongosh shows 20 documents at a time; "it" fetches the next 20.
constexpr long long kShellBatchSize = 20;

constexpr const char* kHelp =
    "  use <db>                          switch the current database\n"
    "  db                                print the current database\n"
    "  show dbs | show collections       list databases / collections\n"
    "  db.createCollection(name)         create a collection\n"
    "  db.getCollectionNames()           list collections as an array\n"
    "  db.dropDatabase()                 drop the current database\n"
    "  db.<coll>.insertOne(doc)          insert a document\n"
    "  db.<coll>.insertMany([docs])      insert documents in order\n"
    "  db.<coll>.find([filter], [proj])  query; may be followed by .sort(spec) .skip(n)\n"
    "                                    .limit(n) .batchSize(n) .hint(index) .explain()\n"
    "  it                                show more results of the last find\n"
    "  db.<coll>.findOne([filter], [proj]) first matching document\n"
    "  db.<coll>.countDocuments([filter]) number of matching documents\n"
    "  db.<coll>.aggregate([stages], [{explain: true}])  run an aggregation pipeline\n"
    "  db.<coll>.updateOne(filter, update, [{upsert: true}])\n"
    "  db.<coll>.updateMany(filter, update, [{upsert: true}])\n"
    "  db.<coll>.replaceOne(filter, doc, [{upsert: true}])\n"
    "  db.<coll>.deleteOne(filter)       delete the first match\n"
    "  db.<coll>.deleteMany(filter)      delete all matches\n"
    "  db.<coll>.createIndex(keys, [{unique, sparse, name}])\n"
    "  db.<coll>.createIndexes([keys...], [options])\n"
    "  db.<coll>.getIndexes()            list the indexes\n"
    "  db.<coll>.dropIndex(nameOrKeys)   drop one index\n"
    "  db.<coll>.dropIndexes([names])    drop all indexes but _id (or the given ones)\n"
    "  db.<coll>.drop()                  drop the collection\n"
    "  exit                              quit the shell";

// Raised for statements the shell cannot parse; reported as "SyntaxError: ...".
class SyntaxError : public std::exception {
public:
    explicit SyntaxError(std::string message) : message_(std::move(message)) {}
    const char* what() const noexcept override {
        return message_.c_str();
    }

private:
    std::string message_;
};

std::string_view trim(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) {
        return {};
    }
    const auto last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

bool startsWith(std::string_view text, std::string_view prefix) {
    return text.substr(0, prefix.size()) == prefix;
}

BSONElement arg(const BSONObj& args, int index) {
    return args.getField(std::to_string(index));
}

BSONObj optionalObjectArg(const BSONObj& args, int index, std::string_view method) {
    const BSONElement element = arg(args, index);
    if (element.eoo()) {
        return BSONObj();
    }
    uassert(ErrorCodes::TypeMismatch,
            std::string(method) + " argument " + std::to_string(index) + " must be an object",
            element.type() == Object);
    return element.embeddedObject();
}

BSONObj requiredObjectArg(const BSONObj& args, int index, std::string_view method) {
    uassert(ErrorCodes::BadValue,
            std::string(method) + " requires argument " + std::to_string(index),
            !arg(args, index).eoo());
    return optionalObjectArg(args, index, method);
}

long long requiredNumberArg(const BSONObj& args, std::string_view method) {
    const BSONElement element = arg(args, 0);
    uassert(ErrorCodes::TypeMismatch, std::string(method) + " requires a number", element.isNumber());
    return element.numberLong();
}

// Splits "users.find({a: 1}).sort({b: -1}).limit(5)" (the text after "db.") into calls. The
// first name keeps its dots ("users.find"); arguments are parsed as a JSON array.
std::vector<ShellSession::Call> parseCalls(std::string_view text) {
    std::vector<ShellSession::Call> calls;
    std::size_t position = 0;
    while (position < text.size()) {
        const std::size_t open = text.find('(', position);
        if (open == std::string_view::npos) {
            throw SyntaxError("expected '(' after " + std::string(text.substr(position)));
        }
        ShellSession::Call call;
        call.name = std::string(trim(text.substr(position, open - position)));

        // Find the matching ')', ignoring parentheses inside string literals.
        int depth = 0;
        char quote = 0;
        std::size_t close = std::string_view::npos;
        for (std::size_t i = open; i < text.size(); ++i) {
            const char c = text[i];
            if (quote) {
                if (c == '\\') {
                    ++i;
                } else if (c == quote) {
                    quote = 0;
                }
            } else if (c == '"' || c == '\'') {
                quote = c;
            } else if (c == '(') {
                ++depth;
            } else if (c == ')' && --depth == 0) {
                close = i;
                break;
            }
        }
        if (close == std::string_view::npos) {
            throw SyntaxError("missing ')' in call to " + call.name);
        }
        try {
            call.args = fromjson("[" + std::string(text.substr(open + 1, close - open - 1)) + "]");
        } catch (const DBException& exception) {
            throw SyntaxError(exception.reason());
        }
        calls.push_back(std::move(call));

        position = close + 1;
        while (position < text.size() && (text[position] == ' ' || text[position] == '\t')) {
            ++position;
        }
        if (position < text.size()) {
            if (text[position] != '.') {
                throw SyntaxError("unexpected text after call: " + std::string(text.substr(position)));
            }
            ++position;
        }
    }
    return calls;
}

std::string joinLines(const std::vector<BSONObj>& docs) {
    std::string out;
    for (const BSONObj& doc : docs) {
        if (!out.empty()) {
            out += '\n';
        }
        out += doc.toString();
    }
    return out;
}

} // namespace

std::string ShellSession::execute(std::string_view statement) {
    std::string_view text = trim(statement);
    while (!text.empty() && text.back() == ';') {
        text = trim(text.substr(0, text.size() - 1));
    }
    if (text.empty()) {
        return "";
    }

    try {
        if (text == "exit" || text == "quit" || text == "exit()" || text == "quit()") {
            exitRequested_ = true;
            return "";
        }
        if (text == "help") {
            return kHelp;
        }
        if (text == "db") {
            return db_;
        }
        if (text == "it") {
            return nextPage();
        }
        if (startsWith(text, "use ")) {
            const std::string name(trim(text.substr(4)));
            uassert(ErrorCodes::InvalidNamespace,
                    "Invalid database name: " + name,
                    NamespaceString::validDBName(name));
            db_ = name;
            return "switched to db " + db_;
        }

        auto opCtx = service_->makeOperationContext();
        CollectionCatalog* catalog = CollectionCatalog::get(opCtx.get());
        if (text == "show dbs" || text == "show databases") {
            std::string out;
            for (const std::string& name : catalog->getAllDbNames()) {
                out += (out.empty() ? "" : "\n") + name;
            }
            return out;
        }
        if (text == "show collections" || text == "show tables") {
            std::string out;
            for (const NamespaceString& nss : catalog->getAllCollectionNamesFromDb(db_)) {
                out += (out.empty() ? "" : "\n") + std::string(nss.coll());
            }
            return out;
        }

        if (!startsWith(text, "db.") || text.back() != ')') {
            throw SyntaxError("unrecognized statement: " + std::string(text) + " (try 'help')");
        }
        return executeDbCall(parseCalls(text.substr(3)));
    } catch (const SyntaxError& error) {
        return std::string("SyntaxError: ") + error.what();
    } catch (const DBException& exception) {
        return "MongoServerError[" + exception.toStatus().codeString() + "]: " + exception.reason();
    }
}

std::string ShellSession::executeDbCall(const std::vector<Call>& calls) {
    const std::string& callee = calls.front().name;
    // Collection names may contain dots: in db.a.b.find(), the collection is "a.b".
    const std::size_t lastDot = callee.rfind('.');
    if (lastDot == std::string::npos) {
        if (calls.size() > 1) {
            throw SyntaxError("chained calls are only supported after find()");
        }
        return executeDatabaseMethod(callee, calls.front().args);
    }
    const std::string_view collection = std::string_view(callee).substr(0, lastDot);
    const std::string_view method = std::string_view(callee).substr(lastDot + 1);
    if (method == "find") {
        return executeFind(collection, calls);
    }
    if (calls.size() > 1) {
        throw SyntaxError("chained calls are only supported after find()");
    }
    return executeCollectionMethod(collection, method, calls.front().args);
}

std::string ShellSession::executeFind(std::string_view collection, const std::vector<Call>& calls) {
    FindCommandRequest request;
    request.nss = NamespaceString(db_, collection);
    request.filter = optionalObjectArg(calls[0].args, 0, "find");
    request.projection = optionalObjectArg(calls[0].args, 1, "find");
    request.batchSize = kShellBatchSize;
    bool explain = false;
    for (std::size_t i = 1; i < calls.size(); ++i) {
        const Call& call = calls[i];
        if (explain) {
            throw SyntaxError("explain() must be the last call");
        }
        if (call.name == "sort") {
            request.sort = requiredObjectArg(call.args, 0, call.name);
        } else if (call.name == "skip") {
            request.skip = requiredNumberArg(call.args, call.name);
        } else if (call.name == "limit") {
            // As in mongosh, a negative limit means "this many, in a single batch".
            const long long limit = requiredNumberArg(call.args, call.name);
            request.limit = limit < 0 ? -limit : limit;
            request.singleBatch = limit < 0;
        } else if (call.name == "batchSize") {
            request.batchSize = requiredNumberArg(call.args, call.name);
        } else if (call.name == "hint") {
            const BSONElement hint = arg(call.args, 0);
            request.hint = hint.type() == String ? BSON("$hint" << hint.valueStringData())
                                                 : requiredObjectArg(call.args, 0, call.name);
        } else if (call.name == "explain") {
            explain = true;
        } else {
            throw SyntaxError("cursor." + call.name + " is not a function");
        }
    }

    auto opCtx = service_->makeOperationContext();
    if (explain) {
        return explainFind(opCtx.get(), std::move(request));
    }

    // Starting a new query abandons the previous cursor.
    if (cursorId_ != 0) {
        killCursor(opCtx.get(), cursorId_);
        cursorId_ = 0;
    }
    const CursorResponse response = uassertStatusOK(runFind(opCtx.get(), request));
    cursorId_ = response.cursorId;
    cursorNss_ = response.nss;
    return formatBatch(response);
}

std::string ShellSession::explainFind(OperationContext* opCtx, FindCommandRequest request) {
    request.batchSize.reset();
    auto query = uassertStatusOK(CanonicalQuery::canonicalize(std::move(request)));
    const BSONObj parsedQuery = query->root()->serialize();
    const NamespaceString nss = query->nss();
    const Collection* collection = CollectionCatalog::get(opCtx)->lookupCollectionByNamespace(nss);
    auto executor = getExecutorFind(opCtx, collection, std::move(query));
    long long returned = 0;
    BSONObj doc;
    while (executor->getNext(&doc) == PlanExecutor::ADVANCED) {
        ++returned;
    }
    BSONObjBuilder result;
    {
        BSONObjBuilder planner(result.subobjStart("queryPlanner"));
        planner.append("namespace", nss.ns());
        planner.append("parsedQuery", parsedQuery);
        for (const BSONElement& field : executor->explainQueryPlanner()) {
            planner.append(field);
        }
    }
    BSONObjBuilder stats(result.subobjStart("executionStats"));
    stats.append("nReturned", returned);
    stats.append("executionStages", executor->explain());
    stats.done();
    return result.obj().toString();
}

std::string ShellSession::nextPage() {
    if (cursorId_ == 0) {
        return "no cursor";
    }
    auto opCtx = service_->makeOperationContext();
    auto response = runGetMore(opCtx.get(), cursorNss_, cursorId_, kShellBatchSize);
    if (!response.isOK()) {
        cursorId_ = 0;
        uassertStatusOK(response.getStatus());
    }
    cursorId_ = response.getValue().cursorId;
    return formatBatch(response.getValue());
}

std::string ShellSession::formatBatch(const CursorResponse& response) {
    std::string out = joinLines(response.batch);
    if (response.cursorId != 0) {
        out += (out.empty() ? "" : "\n") + std::string("Type \"it\" for more");
    }
    return out;
}

std::string ShellSession::executeDatabaseMethod(std::string_view method, const BSONObj& args) {
    auto opCtx = service_->makeOperationContext();
    if (method == "createCollection") {
        const BSONElement name = arg(args, 0);
        uassert(ErrorCodes::TypeMismatch, "createCollection requires a string name", name.type() == String);
        uassertStatusOK(createCollection(opCtx.get(), NamespaceString(db_, name.valueStringData())));
        return BSON("ok" << 1).toString();
    }
    if (method == "dropDatabase") {
        uassertStatusOK(dropDatabase(opCtx.get(), db_));
        return BSON("ok" << 1 << "dropped" << db_).toString();
    }
    if (method == "getName") {
        return db_;
    }
    if (method == "getCollectionNames") {
        BSONArrayBuilder names;
        for (const NamespaceString& nss : CollectionCatalog::get(opCtx.get())->getAllCollectionNamesFromDb(db_)) {
            names.append(nss.coll());
        }
        std::string out;
        names.arr().toString(out, true, 0);
        return out;
    }
    throw SyntaxError("db." + std::string(method) + " is not a function");
}

std::string ShellSession::executeCollectionMethod(std::string_view collection,
                                                  std::string_view method,
                                                  const BSONObj& args) {
    const NamespaceString nss(db_, collection);
    auto opCtx = service_->makeOperationContext();
    OperationContext* op = opCtx.get();

    if (method == "insertOne") {
        const BSONObj stored = uassertStatusOK(Helpers::insert(op, nss, requiredObjectArg(args, 0, method)));
        return BSON("acknowledged" << true << "insertedId" << stored["_id"]).toString();
    }
    if (method == "insertMany") {
        const BSONElement docs = arg(args, 0);
        uassert(ErrorCodes::TypeMismatch, "insertMany requires an array of documents", docs.type() == Array);
        BSONObjBuilder result;
        result.append("acknowledged", true);
        BSONObjBuilder ids(result.subobjStart("insertedIds"));
        int inserted = 0;
        for (BSONElement doc : docs.embeddedObject()) {
            uassert(ErrorCodes::TypeMismatch, "insertMany: every element must be a document", doc.type() == Object);
            // Ordered semantics: stop at the first failure; earlier inserts stay.
            auto stored = Helpers::insert(op, nss, doc.embeddedObject());
            if (!stored.isOK()) {
                uassertStatusOK(stored.getStatus().withContext(
                    "insertMany inserted " + std::to_string(inserted) + " document(s) before failing"));
            }
            ids.appendAs(stored.getValue()["_id"], std::to_string(inserted++));
        }
        ids.done();
        return result.obj().toString();
    }
    if (method == "findOne") {
        FindCommandRequest request;
        request.nss = nss;
        request.filter = optionalObjectArg(args, 0, method);
        request.projection = optionalObjectArg(args, 1, method);
        request.limit = 1;
        request.singleBatch = true;
        const CursorResponse response = uassertStatusOK(runFind(op, request));
        return response.batch.empty() ? "null" : response.batch.front().toString();
    }
    if (method == "countDocuments") {
        // Like mongosh: [{$match: filter}, {$group: {_id: 1, n: {$sum: 1}}}].
        const BSONObj pipeline = BSON("" << BSON_ARRAY(BSON("$match" << optionalObjectArg(args, 0, method))
                                                       << BSON("$group" << BSON("_id" << 1 << "n" << BSON("$sum" << 1)))));
        const auto results = uassertStatusOK(runAggregate(op, nss, pipeline.firstElement()));
        return results.empty() ? "0" : results.front()["n"].toString(false);
    }
    if (method == "aggregate") {
        const BSONElement pipeline = arg(args, 0);
        const BSONObj options = optionalObjectArg(args, 1, method);
        for (const BSONElement& option : options) {
            uassert(static_cast<ErrorCodes::Error>(40415),
                    "BSON field 'aggregate." + std::string(option.fieldNameStringData()) + "' is an unknown field.",
                    option.fieldNameStringData() == "explain");
        }
        if (options["explain"].trueValue()) {
            return uassertStatusOK(explainAggregate(op, nss, pipeline)).toString();
        }
        return joinLines(uassertStatusOK(runAggregate(op, nss, pipeline)));
    }
    if (method == "deleteOne" || method == "deleteMany") {
        DeleteRequest request{nss, requiredObjectArg(args, 0, method), method == "deleteMany"};
        const long long deleted = uassertStatusOK(performDelete(op, request));
        return BSON("acknowledged" << true << "deletedCount" << deleted).toString();
    }
    if (method == "updateOne" || method == "updateMany" || method == "replaceOne") {
        UpdateRequest request;
        request.nss = nss;
        request.query = requiredObjectArg(args, 0, method);
        request.update = requiredObjectArg(args, 1, method);
        request.multi = method == "updateMany";
        request.upsert = optionalObjectArg(args, 2, method)["upsert"].trueValue();
        // mongosh checks the shape of the update on the client before sending it.
        const bool hasOperators = !request.update.isEmpty() &&
            request.update.firstElement().fieldNameStringData().substr(0, 1) == "$";
        if (method == "replaceOne" && hasOperators) {
            return "MongoInvalidArgumentError: Replacement document must not contain atomic operators";
        }
        if (method != "replaceOne" && !hasOperators) {
            return "MongoInvalidArgumentError: Update document requires atomic operators";
        }
        const UpdateResult result = uassertStatusOK(performUpdate(op, request));
        BSONObjBuilder reply;
        reply.append("acknowledged", true);
        if (result.upsertedId) {
            reply.appendAs(result.upsertedId->firstElement(), "insertedId");
        } else {
            reply.appendNull("insertedId");
        }
        reply.append("matchedCount", result.numMatched);
        reply.append("modifiedCount", result.numModified);
        reply.append("upsertedCount", result.upsertedId ? 1 : 0);
        return reply.obj().toString();
    }
    if (method == "drop") {
        // Like mongosh: false instead of an error when the collection does not exist.
        return dropCollection(op, nss).isOK() ? "true" : "false";
    }
    if (method == "createIndex" || method == "createIndexes") {
        // mongosh turns each key pattern into a full spec, naming it after its fields.
        std::vector<BSONObj> keyPatterns;
        if (method == "createIndex") {
            keyPatterns.push_back(requiredObjectArg(args, 0, method));
        } else {
            const BSONElement list = arg(args, 0);
            uassert(ErrorCodes::TypeMismatch, "createIndexes requires an array of key patterns", list.type() == Array);
            for (const BSONElement& keys : list.embeddedObject()) {
                uassert(ErrorCodes::TypeMismatch, "createIndexes: key patterns must be objects", keys.type() == Object);
                keyPatterns.push_back(keys.embeddedObject());
            }
        }
        const BSONObj options = optionalObjectArg(args, 1, method);
        std::vector<BSONObj> specs;
        BSONArrayBuilder names;
        for (const BSONObj& keys : keyPatterns) {
            BSONObjBuilder spec;
            spec.append("key", keys);
            const std::string name = options.hasField("name") && method == "createIndex"
                ? options["name"].str()
                : IndexDescriptor::makeIndexName(keys);
            spec.append("name", name);
            for (const BSONElement& option : options) {
                if (option.fieldNameStringData() != "name") {
                    spec.append(option);
                }
            }
            specs.push_back(spec.obj());
            names.append(name);
        }
        uassertStatusOK(createIndexes(op, nss, specs));
        if (method == "createIndex") {
            return specs.front()["name"].str();
        }
        std::string out;
        names.arr().toString(out, true, 0);
        return out;
    }
    if (method == "getIndexes") {
        const Collection* coll = CollectionCatalog::get(op)->lookupCollectionByNamespace(nss);
        uassert(ErrorCodes::NamespaceNotFound, "ns does not exist: " + nss.ns(), coll);
        BSONArrayBuilder specs;
        for (const IndexCatalogEntry* entry : coll->getIndexCatalog()->getEntries()) {
            specs.append(entry->descriptor()->infoObj());
        }
        std::string out;
        specs.arr().toString(out, true, 0);
        return out;
    }
    if (method == "dropIndex" || method == "dropIndexes") {
        BSONElement index = arg(args, 0);
        const BSONObj all = BSON("0" << "*");
        if (index.eoo()) {
            uassert(ErrorCodes::BadValue, "dropIndex requires an index name or key pattern", method == "dropIndexes");
            index = all.firstElement();
        }
        return uassertStatusOK(dropIndexes(op, nss, index)).toString();
    }
    throw SyntaxError("db." + std::string(collection) + "." + std::string(method) + " is not a function");
}

} // namespace mongo
