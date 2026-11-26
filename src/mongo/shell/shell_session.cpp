#include "mongo/shell/shell_session.h"

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/bson/json.h"
#include "mongo/db/catalog/collection_catalog.h"
#include "mongo/db/catalog/create_collection.h"
#include "mongo/db/dbhelpers.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

constexpr const char* kHelp =
    "  use <db>                          switch the current database\n"
    "  db                                print the current database\n"
    "  show dbs | show collections       list databases / collections\n"
    "  db.createCollection(name)         create a collection\n"
    "  db.getCollectionNames()           list collections as an array\n"
    "  db.dropDatabase()                 drop the current database\n"
    "  db.<coll>.insertOne(doc)          insert a document\n"
    "  db.<coll>.insertMany([docs])      insert documents in order\n"
    "  db.<coll>.find()                  list all documents\n"
    "  db.<coll>.findOne([{_id: v}])     first document, or the one with that _id\n"
    "  db.<coll>.countDocuments()        number of documents\n"
    "  db.<coll>.deleteOne({_id: v})     delete by _id\n"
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

// Returns the _id element of a filter shaped exactly like {_id: <value>}.
BSONElement requireIdFilter(const BSONObj& filter, std::string_view method) {
    uassert(ErrorCodes::NotImplemented,
            std::string(method) + " only supports {_id: <value>} filters until Step 7",
            filter.nFields() == 1 && filter.firstElement().fieldNameStringData() == "_id");
    return filter.firstElement();
}

void requireEmptyFilter(const BSONObj& filter, std::string_view method) {
    uassert(ErrorCodes::NotImplemented,
            std::string(method) + " does not support query filters until Step 7",
            filter.isEmpty());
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
        const std::size_t open = text.find('(');
        const std::string_view callee = text.substr(3, open - 3);
        const std::string argsText(text.substr(open + 1, text.size() - open - 2));
        BSONObj args;
        try {
            // Parsing the arguments as a JSON array handles nesting, quotes and constructors.
            args = fromjson("[" + argsText + "]");
        } catch (const DBException& exception) {
            throw SyntaxError(exception.reason());
        }
        return executeDbCall(callee, args);
    } catch (const SyntaxError& error) {
        return std::string("SyntaxError: ") + error.what();
    } catch (const DBException& exception) {
        return "MongoServerError[" + exception.toStatus().codeString() + "]: " + exception.reason();
    }
}

std::string ShellSession::executeDbCall(std::string_view callee, const BSONObj& args) {
    // Collection names may contain dots: in db.a.b.find(), the collection is "a.b".
    const std::size_t lastDot = callee.rfind('.');
    if (lastDot == std::string_view::npos) {
        return executeDatabaseMethod(callee, args);
    }
    return executeCollectionMethod(callee.substr(0, lastDot), callee.substr(lastDot + 1), args);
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
    if (method == "find") {
        requireEmptyFilter(optionalObjectArg(args, 0, method), method);
        return joinLines(Helpers::findAll(op, nss));
    }
    if (method == "findOne") {
        const BSONObj filter = optionalObjectArg(args, 0, method);
        if (filter.isEmpty()) {
            const auto docs = Helpers::findAll(op, nss);
            return docs.empty() ? "null" : docs.front().toString();
        }
        const auto doc = Helpers::findById(op, nss, requireIdFilter(filter, method));
        return doc ? doc->toString() : "null";
    }
    if (method == "countDocuments") {
        requireEmptyFilter(optionalObjectArg(args, 0, method), method);
        return std::to_string(Helpers::count(op, nss));
    }
    if (method == "deleteOne") {
        const BSONObj filter = requiredObjectArg(args, 0, method);
        const long long deleted = Helpers::deleteById(op, nss, requireIdFilter(filter, method));
        return BSON("acknowledged" << true << "deletedCount" << deleted).toString();
    }
    if (method == "drop") {
        // Like mongosh: false instead of an error when the collection does not exist.
        return dropCollection(op, nss).isOK() ? "true" : "false";
    }
    throw SyntaxError("db." + std::string(collection) + "." + std::string(method) + " is not a function");
}

} // namespace mongo
