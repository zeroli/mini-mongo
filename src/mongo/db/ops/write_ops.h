#pragma once

#include <optional>

#include "mongo/base/status_with.h"
#include "mongo/bson/bsonobj.h"
#include "mongo/db/namespace_string.h"
#include "mongo/db/operation_context.h"

namespace mongo {

// One statement of an update command: {q: <filter>, u: <update>, multi, upsert}.
struct UpdateRequest {
    NamespaceString nss;
    BSONObj query;
    BSONObj update;
    bool multi = false;
    bool upsert = false;
};

struct UpdateResult {
    long long numMatched = 0;
    long long numModified = 0;
    // The _id of the inserted document if the upsert inserted one.
    std::optional<BSONObj> upsertedId;  // {_id: <value>}
};

// Runs COLLSCAN(query) -> UPDATE. With `upsert` and no match, inserts a document built from the
// query's equalities and the update. A replacement update cannot be `multi`.
StatusWith<UpdateResult> performUpdate(OperationContext* opCtx, const UpdateRequest& request);

// One statement of a delete command: {q: <filter>, limit: 0 | 1}.
struct DeleteRequest {
    NamespaceString nss;
    BSONObj query;
    bool multi = false;
};

// Runs COLLSCAN(query) -> DELETE and returns the number of deleted documents.
StatusWith<long long> performDelete(OperationContext* opCtx, const DeleteRequest& request);

} // namespace mongo
