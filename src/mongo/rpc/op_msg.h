#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "mongo/bson/bsonobj.h"

namespace mongo {

// A command request as carried by an OP_MSG message: a body document such as
// {insert: "users", ordered: true, $db: "test"} plus optional document sequences. Drivers send
// bulk payloads such as insert's "documents" as a sequence instead of a huge array in the body.
// Step 14 reads and writes these from the wire; until then they are built in memory.
struct OpMsgRequest {
    struct DocumentSequence {
        std::string name;
        std::vector<BSONObj> objs;
    };

    BSONObj body;
    std::vector<DocumentSequence> sequences;

    // A request for `body` with "$db": db appended.
    static OpMsgRequest fromDBAndBody(std::string_view db, const BSONObj& body);

    // The "$db" field; throws if it is missing.
    std::string getDatabase() const;

    // The first field of the body, e.g. "insert".
    std::string_view getCommandName() const;

    // The objects of the body array `name`, or of the document sequence `name`. Throws if both
    // exist or if `required` and neither does.
    std::vector<BSONObj> getObjects(std::string_view commandName, std::string_view name, bool required) const;
};

} // namespace mongo
