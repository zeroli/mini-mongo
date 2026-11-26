#pragma once

#include <string_view>

#include "mongo/bson/bsonobj.h"
#include "mongo/rpc/op_msg.h"

namespace mongo {

// A connection to a server that runs commands, like MongoDB's DBClientBase. The shell only talks
// to the server through this interface; Step 14 adds an implementation that goes over TCP.
class DBClientBase {
public:
    virtual ~DBClientBase() = default;

    // Sends one command and returns the reply, which may be an error reply {ok: 0, ...}.
    virtual BSONObj runCommand(const OpMsgRequest& request) = 0;

    // runCommand(command on `db`), throwing a DBException with the server's code on {ok: 0}.
    BSONObj runCommandChecked(std::string_view db, const BSONObj& command);
};

} // namespace mongo
