#include "mongo/shell/shell_session.h"

#include <optional>

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/bson/json.h"
#include "mongo/db/dbdirectclient.h"
#include "mongo/db/index/index_descriptor.h"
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
    "  db.runCommand(cmd)                run a database command, e.g. {ping: 1}\n"
    "  db.adminCommand(cmd)              run a command on the admin database\n"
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

// mongosh prints numbers as JavaScript does, so the server's {ok: 1.0} shows as ok: 1.
BSONObj formatReply(const BSONObj& reply) {
    BSONObjBuilder builder;
    for (const BSONElement& field : reply) {
        if (field.fieldNameStringData() == "ok" && field.isNumber() &&
            field.numberDouble() == static_cast<double>(field.numberInt())) {
            builder.append("ok", field.numberInt());
        } else {
            builder.append(field);
        }
    }
    return builder.obj();
}

std::vector<BSONObj> cursorBatch(const BSONObj& reply, const char* batchField) {
    std::vector<BSONObj> docs;
    for (const BSONElement& doc : reply["cursor"].embeddedObject()[batchField].embeddedObject()) {
        docs.push_back(doc.embeddedObject().getOwned());
    }
    return docs;
}

// Write commands succeed even when statements fail; like a driver, report the first failure.
void throwFirstWriteError(const BSONObj& reply, const std::string& context = "") {
    const BSONElement errors = reply["writeErrors"];
    if (errors.type() != Array || errors.embeddedObject().isEmpty()) {
        return;
    }
    const BSONObj error = errors.embeddedObject().firstElement().embeddedObject();
    Status status(static_cast<ErrorCodes::Error>(error["code"].numberInt()), error["errmsg"].str());
    uassertStatusOK(context.empty() ? status : status.withContext(context));
}

// Drivers add the _id on the client so that they can report it without a round trip.
BSONObj withGeneratedId(const BSONObj& doc) {
    if (doc.hasField("_id")) {
        return doc;
    }
    BSONObjBuilder builder;
    builder.genOID();
    for (const BSONElement& field : doc) {
        builder.append(field);
    }
    return builder.obj();
}

} // namespace

ShellSession::ShellSession(ServiceContext* service) : client_(std::make_unique<DBDirectClient>(service)) {}

BSONObj ShellSession::runCommand(const BSONObj& command, std::string_view db) {
    return client_->runCommandChecked(db.empty() ? std::string_view(db_) : db, command);
}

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
        if (text == "show dbs" || text == "show databases") {
            const BSONObj reply = runCommand(BSON("listDatabases" << 1 << "nameOnly" << true), "admin");
            std::string out;
            for (const BSONElement& db : reply["databases"].embeddedObject()) {
                out += (out.empty() ? "" : "\n") + db.embeddedObject()["name"].str();
            }
            return out;
        }
        if (text == "show collections" || text == "show tables") {
            const BSONObj reply = runCommand(BSON("listCollections" << 1 << "nameOnly" << true));
            std::string out;
            for (const BSONObj& collection : cursorBatch(reply, "firstBatch")) {
                out += (out.empty() ? "" : "\n") + collection["name"].str();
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
    const BSONObj filter = optionalObjectArg(calls[0].args, 0, "find");
    const BSONObj projection = optionalObjectArg(calls[0].args, 1, "find");
    BSONObj sort;
    BSONObj hint;
    long long skip = 0;
    std::optional<long long> limit;
    long long batchSize = kShellBatchSize;
    bool singleBatch = false;
    bool explain = false;
    for (std::size_t i = 1; i < calls.size(); ++i) {
        const Call& call = calls[i];
        if (explain) {
            throw SyntaxError("explain() must be the last call");
        }
        if (call.name == "sort") {
            sort = requiredObjectArg(call.args, 0, call.name);
        } else if (call.name == "skip") {
            skip = requiredNumberArg(call.args, call.name);
        } else if (call.name == "limit") {
            // As in mongosh, a negative limit means "this many, in a single batch".
            const long long value = requiredNumberArg(call.args, call.name);
            limit = value < 0 ? -value : value;
            singleBatch = value < 0;
        } else if (call.name == "batchSize") {
            batchSize = requiredNumberArg(call.args, call.name);
        } else if (call.name == "hint") {
            const BSONElement value = arg(call.args, 0);
            hint = value.type() == String ? BSON("$hint" << value.valueStringData())
                                          : requiredObjectArg(call.args, 0, call.name);
        } else if (call.name == "explain") {
            explain = true;
        } else {
            throw SyntaxError("cursor." + call.name + " is not a function");
        }
    }

    BSONObjBuilder command;
    command.append("find", collection);
    if (!filter.isEmpty()) {
        command.append("filter", filter);
    }
    if (!projection.isEmpty()) {
        command.append("projection", projection);
    }
    if (!sort.isEmpty()) {
        command.append("sort", sort);
    }
    if (!hint.isEmpty()) {
        command.append("hint", hint);
    }
    if (skip > 0) {
        command.append("skip", skip);
    }
    if (limit) {
        command.append("limit", *limit);
    }
    if (!explain) {
        command.append("batchSize", batchSize);
    }
    if (singleBatch) {
        command.append("singleBatch", true);
    }

    if (explain) {
        return formatReply(runCommand(BSON("explain" << command.obj() << "verbosity" << "executionStats"))).toString();
    }

    // Starting a new query abandons the previous cursor.
    if (cursorId_ != 0) {
        client_->runCommand(OpMsgRequest::fromDBAndBody(
            db_, BSON("killCursors" << cursorCollection_ << "cursors" << BSON_ARRAY(cursorId_))));
        cursorId_ = 0;
    }
    const BSONObj reply = runCommand(command.obj());
    cursorId_ = reply["cursor"].embeddedObject()["id"].numberLong();
    cursorCollection_ = std::string(collection);
    return formatBatch(reply, "firstBatch");
}

std::string ShellSession::nextPage() {
    if (cursorId_ == 0) {
        return "no cursor";
    }
    BSONObj reply;
    try {
        reply = runCommand(BSON("getMore" << cursorId_ << "collection" << cursorCollection_ << "batchSize"
                                          << kShellBatchSize));
    } catch (const DBException&) {
        cursorId_ = 0;
        throw;
    }
    cursorId_ = reply["cursor"].embeddedObject()["id"].numberLong();
    return formatBatch(reply, "nextBatch");
}

std::string ShellSession::formatBatch(const BSONObj& reply, const char* batchField) {
    std::string out = joinLines(cursorBatch(reply, batchField));
    if (cursorId_ != 0) {
        out += (out.empty() ? "" : "\n") + std::string("Type \"it\" for more");
    }
    return out;
}

std::string ShellSession::executeDatabaseMethod(std::string_view method, const BSONObj& args) {
    if (method == "createCollection") {
        const BSONElement name = arg(args, 0);
        uassert(ErrorCodes::TypeMismatch, "createCollection requires a string name", name.type() == String);
        runCommand(BSON("create" << name.valueStringData()));
        return BSON("ok" << 1).toString();
    }
    if (method == "dropDatabase") {
        const BSONObj reply = runCommand(BSON("dropDatabase" << 1));
        return BSON("ok" << 1 << "dropped" << reply["dropped"].str()).toString();
    }
    if (method == "getName") {
        return db_;
    }
    if (method == "getCollectionNames") {
        BSONArrayBuilder names;
        for (const BSONObj& collection :
             cursorBatch(runCommand(BSON("listCollections" << 1 << "nameOnly" << true)), "firstBatch")) {
            names.append(collection["name"].str());
        }
        std::string out;
        names.arr().toString(out, true, 0);
        return out;
    }
    if (method == "runCommand" || method == "adminCommand") {
        // db.runCommand("ping") is short for db.runCommand({ping: 1}).
        const BSONElement command = arg(args, 0);
        const BSONObj body = command.type() == String ? BSON(command.valueStringData() << 1)
                                                      : requiredObjectArg(args, 0, method);
        return formatReply(runCommand(body, method == "adminCommand" ? "admin" : "")).toString();
    }
    throw SyntaxError("db." + std::string(method) + " is not a function");
}

std::string ShellSession::executeCollectionMethod(std::string_view collection,
                                                  std::string_view method,
                                                  const BSONObj& args) {
    if (method == "insertOne") {
        const BSONObj doc = withGeneratedId(requiredObjectArg(args, 0, method));
        throwFirstWriteError(runCommand(BSON("insert" << collection << "documents" << BSON_ARRAY(doc))));
        return BSON("acknowledged" << true << "insertedId" << doc["_id"]).toString();
    }
    if (method == "insertMany") {
        const BSONElement list = arg(args, 0);
        uassert(ErrorCodes::TypeMismatch, "insertMany requires an array of documents", list.type() == Array);
        BSONArrayBuilder docs;
        BSONObjBuilder result;
        result.append("acknowledged", true);
        BSONObjBuilder ids(result.subobjStart("insertedIds"));
        int index = 0;
        for (const BSONElement& doc : list.embeddedObject()) {
            uassert(ErrorCodes::TypeMismatch, "insertMany: every element must be a document", doc.type() == Object);
            const BSONObj withId = withGeneratedId(doc.embeddedObject());
            docs.append(withId);
            ids.appendAs(withId["_id"], std::to_string(index++));
        }
        ids.done();
        // Ordered: the server stops at the first failure; earlier inserts stay.
        const BSONObj reply = runCommand(BSON("insert" << collection << "documents" << docs.arr() << "ordered" << true));
        throwFirstWriteError(reply, "insertMany inserted " + std::to_string(reply["n"].numberLong()) +
                                        " document(s) before failing");
        return result.obj().toString();
    }
    if (method == "findOne") {
        BSONObjBuilder command;
        command.append("find", collection);
        command.append("filter", optionalObjectArg(args, 0, method));
        const BSONObj projection = optionalObjectArg(args, 1, method);
        if (!projection.isEmpty()) {
            command.append("projection", projection);
        }
        command.append("limit", 1);
        command.append("singleBatch", true);
        const std::vector<BSONObj> batch = cursorBatch(runCommand(command.obj()), "firstBatch");
        return batch.empty() ? "null" : batch.front().toString();
    }
    if (method == "countDocuments") {
        // Like mongosh: [{$match: filter}, {$group: {_id: 1, n: {$sum: 1}}}].
        const BSONArray pipeline = BSON_ARRAY(BSON("$match" << optionalObjectArg(args, 0, method))
                                            << BSON("$group" << BSON("_id" << 1 << "n" << BSON("$sum" << 1))));
        const std::vector<BSONObj> batch = cursorBatch(
            runCommand(BSON("aggregate" << collection << "pipeline" << pipeline << "cursor" << BSONObj())), "firstBatch");
        return batch.empty() ? "0" : batch.front()["n"].toString(false);
    }
    if (method == "aggregate") {
        const BSONElement pipeline = arg(args, 0);
        const BSONObj options = optionalObjectArg(args, 1, method);
        for (const BSONElement& option : options) {
            uassert(static_cast<ErrorCodes::Error>(40415),
                    "BSON field 'aggregate." + std::string(option.fieldNameStringData()) + "' is an unknown field.",
                    option.fieldNameStringData() == "explain");
        }
        BSONObjBuilder command;
        command.append("aggregate", collection);
        if (!pipeline.eoo()) {
            command.appendAs(pipeline, "pipeline");
        }
        if (options["explain"].trueValue()) {
            command.append("explain", true);
            return formatReply(runCommand(command.obj())).toString();
        }
        command.append("cursor", BSONObj());
        return joinLines(cursorBatch(runCommand(command.obj()), "firstBatch"));
    }
    if (method == "deleteOne" || method == "deleteMany") {
        const BSONObj deletion = BSON("q" << requiredObjectArg(args, 0, method) << "limit" << (method == "deleteOne" ? 1 : 0));
        const BSONObj reply = runCommand(BSON("delete" << collection << "deletes" << BSON_ARRAY(deletion)));
        throwFirstWriteError(reply);
        return BSON("acknowledged" << true << "deletedCount" << reply["n"].numberLong()).toString();
    }
    if (method == "updateOne" || method == "updateMany" || method == "replaceOne") {
        const BSONObj query = requiredObjectArg(args, 0, method);
        const BSONObj update = requiredObjectArg(args, 1, method);
        const bool upsert = optionalObjectArg(args, 2, method)["upsert"].trueValue();
        // mongosh checks the shape of the update on the client before sending it.
        const bool hasOperators = !update.isEmpty() && update.firstElement().fieldNameStringData().substr(0, 1) == "$";
        if (method == "replaceOne" && hasOperators) {
            return "MongoInvalidArgumentError: Replacement document must not contain atomic operators";
        }
        if (method != "replaceOne" && !hasOperators) {
            return "MongoInvalidArgumentError: Update document requires atomic operators";
        }
        const BSONObj statement =
            BSON("q" << query << "u" << update << "upsert" << upsert << "multi" << (method == "updateMany"));
        const BSONObj reply = runCommand(BSON("update" << collection << "updates" << BSON_ARRAY(statement)));
        throwFirstWriteError(reply);

        const BSONElement upserted = reply["upserted"];
        const long long upsertedCount = upserted.type() == Array ? upserted.embeddedObject().nFields() : 0;
        BSONObjBuilder result;
        result.append("acknowledged", true);
        if (upsertedCount > 0) {
            result.appendAs(upserted.embeddedObject().firstElement().embeddedObject()["_id"], "insertedId");
        } else {
            result.appendNull("insertedId");
        }
        result.append("matchedCount", reply["n"].numberLong() - upsertedCount);
        result.append("modifiedCount", reply["nModified"].numberLong());
        result.append("upsertedCount", upsertedCount);
        return result.obj().toString();
    }
    if (method == "drop") {
        // Like mongosh: false instead of an error when the collection does not exist.
        const BSONObj reply = client_->runCommand(OpMsgRequest::fromDBAndBody(db_, BSON("drop" << collection)));
        return reply["ok"].trueValue() ? "true" : "false";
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
        BSONArrayBuilder specs;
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
            specs.append(spec.obj());
            names.append(name);
        }
        runCommand(BSON("createIndexes" << collection << "indexes" << specs.arr()));
        const BSONArray created = names.arr();
        if (method == "createIndex") {
            return created.firstElement().str();
        }
        std::string out;
        created.toString(out, true, 0);
        return out;
    }
    if (method == "getIndexes") {
        BSONArrayBuilder specs;
        for (const BSONObj& spec : cursorBatch(runCommand(BSON("listIndexes" << collection)), "firstBatch")) {
            specs.append(spec);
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
        BSONObjBuilder command;
        command.append("dropIndexes", collection);
        command.appendAs(index, "index");
        return formatReply(runCommand(command.obj())).toString();
    }
    throw SyntaxError("db." + std::string(collection) + "." + std::string(method) + " is not a function");
}

} // namespace mongo
