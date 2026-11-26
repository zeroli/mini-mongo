#include "mongo/db/storage/record_store.h"

#include "mongo/util/assert_util.h"

namespace mongo {

RecordData RecordStore::dataFor(OperationContext* opCtx, const RecordId& id) const {
    RecordData data;
    invariant(findRecord(opCtx, id, &data));
    return data;
}

} // namespace mongo
