#pragma once

#include <optional>
#include <vector>

#include "mongo/base/status_with.h"
#include "mongo/bson/bsonobj.h"
#include "mongo/db/namespace_string.h"
#include "mongo/db/operation_context.h"

namespace mongo {

// Direct, in-process CRUD helpers on top of the catalog. MongoDB uses its Helpers class for
// internal reads and writes; mini-mongo's shell calls these until the command layer (Step 13)
// and query engine (Steps 7-8) take over.
struct Helpers {
    // Validates and inserts one document in its own unit of work, creating the collection if
    // needed. Returns the stored document (with _id first).
    static StatusWith<BSONObj> insert(OperationContext* opCtx, const NamespaceString& nss, const BSONObj& doc);

    // All documents in natural (insertion) order; empty if the collection does not exist.
    static std::vector<BSONObj> findAll(OperationContext* opCtx, const NamespaceString& nss);

    // Documents matching `filter`, in natural order, at most `limit` of them (0 = no limit).
    // A full collection scan; Step 8 replaces it with a query plan.
    static StatusWith<std::vector<BSONObj>> find(OperationContext* opCtx,
                                                 const NamespaceString& nss,
                                                 const BSONObj& filter,
                                                 long long limit = 0);

    // Deletes the first (`justOne`) or all documents matching `filter` in one unit of work and
    // returns how many were deleted.
    static StatusWith<long long> deleteMatching(OperationContext* opCtx,
                                                const NamespaceString& nss,
                                                const BSONObj& filter,
                                                bool justOne);

    static std::optional<BSONObj> findById(OperationContext* opCtx,
                                           const NamespaceString& nss,
                                           const BSONElement& id);

    // Returns the number of deleted documents (0 or 1).
    static long long deleteById(OperationContext* opCtx, const NamespaceString& nss, const BSONElement& id);

    static long long count(OperationContext* opCtx, const NamespaceString& nss);
};

} // namespace mongo
