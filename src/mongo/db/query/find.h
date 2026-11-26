#pragma once

#include <optional>
#include <vector>

#include "mongo/base/status_with.h"
#include "mongo/bson/bsonobj.h"
#include "mongo/db/namespace_string.h"
#include "mongo/db/operation_context.h"
#include "mongo/db/query/find_command.h"

namespace mongo {

// MongoDB's default size of the first batch of a find.
inline constexpr long long kDefaultFirstBatchSize = 101;

// One batch of results and the cursor to continue from (0 if there is nothing more).
struct CursorResponse {
    NamespaceString nss;
    long long cursorId = 0;
    std::vector<BSONObj> batch;

    // {cursor: {firstBatch|nextBatch: [...], id: NumberLong(..), ns: "db.coll"}, ok: 1}
    BSONObj toBSON(bool isFirstBatch) const;
};

// Runs a find and returns its first batch. If results remain, the executor is parked in the
// CursorManager and the response carries its id.
StatusWith<CursorResponse> runFind(OperationContext* opCtx, const FindCommandRequest& request);

// Continues a cursor. A batch is limited by `batchSize` documents (if given) and by about 16MB.
// The cursor is closed when exhausted or when its collection was dropped (QueryPlanKilled).
StatusWith<CursorResponse> runGetMore(OperationContext* opCtx,
                                      const NamespaceString& nss,
                                      long long cursorId,
                                      std::optional<long long> batchSize);

// Returns whether the cursor existed.
bool killCursor(OperationContext* opCtx, long long cursorId);

} // namespace mongo
