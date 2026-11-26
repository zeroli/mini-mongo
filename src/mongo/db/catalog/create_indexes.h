#pragma once

#include <vector>

#include "mongo/base/status_with.h"
#include "mongo/bson/bsonobj.h"
#include "mongo/db/namespace_string.h"
#include "mongo/db/operation_context.h"

namespace mongo {

// The createIndexes command: validates the specs ({key: {...}, name: "...", unique, sparse}),
// creates the collection if it does not exist, skips indexes that already exist and builds the
// rest, all in one unit of work. Returns the command reply, e.g.
// {createdCollectionAutomatically: false, numIndexesBefore: 1, numIndexesAfter: 2, ok: 1}.
StatusWith<BSONObj> createIndexes(OperationContext* opCtx, const NamespaceString& nss, const std::vector<BSONObj>& specs);

// The dropIndexes command. `index` is an index name, a key pattern, "*" for every index but _id,
// or an array of names. Returns {nIndexesWas: N, ok: 1}.
StatusWith<BSONObj> dropIndexes(OperationContext* opCtx, const NamespaceString& nss, const BSONElement& index);

} // namespace mongo
