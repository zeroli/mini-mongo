#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "mongo/bson/bsonobj.h"
#include "mongo/db/query/find.h"
#include "mongo/db/service_context.h"

namespace mongo {

// Interprets mongosh-like statements against an in-process server:
//     use shop
//     db.users.insertOne({name: "Alice"})
//     db.users.find({age: {$gt: 30}}, {name: 1}).sort({age: -1}).limit(5)
//     it
//     show collections
// The real mongo shell is a JavaScript interpreter talking to mongod over the network; this one
// understands a fixed set of statements and calls the server directly until Step 14.
class ShellSession {
public:
    // One method call of a statement such as db.users.find({...}).limit(5).
    struct Call {
        std::string name;
        BSONObj args;  // {"0": arg0, "1": arg1, ...}
    };

    explicit ShellSession(ServiceContext* service) : service_(service) {}

    // Executes one statement and returns what the shell prints (possibly several lines, no
    // trailing newline). Errors are reported in the returned text, never thrown.
    std::string execute(std::string_view statement);

    bool exitRequested() const {
        return exitRequested_;
    }

    const std::string& currentDb() const {
        return db_;
    }

private:
    std::string executeDbCall(const std::vector<Call>& calls);
    std::string executeDatabaseMethod(std::string_view method, const BSONObj& args);
    std::string executeCollectionMethod(std::string_view collection,
                                        std::string_view method,
                                        const BSONObj& args);
    std::string executeFind(std::string_view collection, const std::vector<Call>& calls);
    std::string explainFind(OperationContext* opCtx, FindCommandRequest request);
    std::string nextPage();
    static std::string formatBatch(const CursorResponse& response);

    ServiceContext* service_;
    std::string db_ = "test";
    bool exitRequested_ = false;
    // The cursor of the last find, continued by "it".
    long long cursorId_ = 0;
    NamespaceString cursorNss_;
};

} // namespace mongo
