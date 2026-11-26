#pragma once

#include <string>
#include <string_view>

#include "mongo/bson/bsonobj.h"
#include "mongo/db/service_context.h"

namespace mongo {

// Interprets mongosh-like statements against an in-process server:
//     use shop
//     db.users.insertOne({name: "Alice"})
//     db.users.find()
//     show collections
// The real mongo shell is a JavaScript interpreter talking to mongod over the network; this one
// understands a fixed set of statements and calls the server directly until Step 14.
class ShellSession {
public:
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
    std::string executeDbCall(std::string_view callee, const BSONObj& args);
    std::string executeDatabaseMethod(std::string_view method, const BSONObj& args);
    std::string executeCollectionMethod(std::string_view collection,
                                        std::string_view method,
                                        const BSONObj& args);

    ServiceContext* service_;
    std::string db_ = "test";
    bool exitRequested_ = false;
};

} // namespace mongo
