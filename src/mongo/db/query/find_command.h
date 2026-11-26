#pragma once

#include <optional>
#include <string_view>

#include "mongo/base/status_with.h"
#include "mongo/bson/bsonobj.h"
#include "mongo/db/namespace_string.h"

namespace mongo {

// The arguments of a find command:
//     {find: "users", filter: {...}, projection: {...}, sort: {...}, skip: 10, limit: 5,
//      batchSize: 20, singleBatch: false}
// MongoDB generates this class from an IDL file (find_command.idl).
struct FindCommandRequest {
    NamespaceString nss;
    BSONObj filter;
    BSONObj projection;
    BSONObj sort;
    long long skip = 0;
    std::optional<long long> limit;
    std::optional<long long> batchSize;
    // Return one batch and close the cursor.
    bool singleBatch = false;
    // Forces a plan: an index key pattern, {$hint: "<index name>"} or {$natural: 1}.
    BSONObj hint;

    // Parses a find command for database `db`. Unknown fields and wrong types are errors.
    static StatusWith<FindCommandRequest> parse(std::string_view db, const BSONObj& command);

    // Checks value ranges and makes the BSON fields owned.
    Status validate();
};

} // namespace mongo
