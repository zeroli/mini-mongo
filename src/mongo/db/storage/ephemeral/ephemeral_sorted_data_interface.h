#pragma once

#include <map>
#include <mutex>
#include <string>

#include "mongo/db/storage/sorted_data_interface.h"

namespace mongo {

// An in-memory index: std::map from KeyString (with RecordId) to the BSON key. Like
// EphemeralRecordStore, writes apply immediately and register rollback handlers, and a mutex
// guards the map: the oplog's index is written without a collection lock.
class EphemeralSortedDataInterface : public SortedDataInterface {
public:
    using SortedDataInterface::SortedDataInterface;

    void insert(OperationContext* opCtx, const std::string& keyString, const BSONObj& key) override;
    void unindex(OperationContext* opCtx, const std::string& keyString) override;
    Status dupKeyCheck(OperationContext* opCtx, std::string_view keyString) const override;
    std::optional<RecordId> findLoc(OperationContext* opCtx, std::string_view keyWithoutRecordId) const override;
    long long numEntries(OperationContext* opCtx) const override;
    std::unique_ptr<Cursor> newCursor(OperationContext* opCtx, bool forward) const override;

protected:
    mutable std::mutex mutex_;
    std::map<std::string, BSONObj, std::less<>> entries_;

private:
    class EphemeralCursor;
};

} // namespace mongo
