#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "mongo/bson/bsonobj.h"
#include "mongo/client/dbclient_base.h"
#include "mongo/db/service_context.h"

namespace mongo {

// Interprets mongosh-like statements:
//     use shop
//     db.users.insertOne({name: "Alice"})
//     db.users.find({age: {$gt: 30}}, {name: 1}).sort({age: -1}).limit(5)
//     it
//     show collections
//     db.runCommand({ping: 1})
// Like mongosh, it turns every statement into database commands ({insert: ...}, {find: ...})
// sent through a DBClientBase, and formats the replies. The real mongo shell is a JavaScript
// interpreter; this one understands a fixed set of statements.
class ShellSession {
public:
    // One method call of a statement such as db.users.find({...}).limit(5).
    struct Call {
        std::string name;
        BSONObj args;  // {"0": arg0, "1": arg1, ...}
    };

    // Talks to an in-process server.
    explicit ShellSession(ServiceContext* service);

    explicit ShellSession(std::unique_ptr<DBClientBase> client) : client_(std::move(client)) {}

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
    // Runs `command` on the current database (or `db`); throws on an error reply.
    BSONObj runCommand(const BSONObj& command, std::string_view db = {});

    std::string executeDbCall(const std::vector<Call>& calls);
    std::string executeDatabaseMethod(std::string_view method, const BSONObj& args);
    std::string executeCollectionMethod(std::string_view collection,
                                        std::string_view method,
                                        const BSONObj& args);
    std::string executeFind(std::string_view collection, const std::vector<Call>& calls);
    std::string nextPage();
    std::string formatBatch(const BSONObj& reply, const char* batchField);

    std::unique_ptr<DBClientBase> client_;
    std::string db_ = "test";
    bool exitRequested_ = false;
    // The cursor of the last find, continued by "it".
    long long cursorId_ = 0;
    std::string cursorCollection_;
};

} // namespace mongo
