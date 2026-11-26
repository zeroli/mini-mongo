#pragma once

#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "mongo/db/storage/ephemeral/ephemeral_record_store.h"
#include "mongo/db/storage/ephemeral/ephemeral_sorted_data_interface.h"
#include "mongo/db/storage/kv/kv_engine.h"

namespace mongo {

// A KVEngine that keeps every table in memory; nothing survives a restart (MongoDB's inMemory
// engine). The table maps are guarded by a mutex because operations on different databases create
// and drop tables concurrently; a table itself relies on the collection lock (no doc locking).
class EphemeralKVEngine : public KVEngine {
public:
    const char* name() const override {
        return "ephemeral";
    }
    std::unique_ptr<RecoveryUnit> newRecoveryUnit() override;
    bool supportsDocLocking() const override {
        return false;
    }
    Status createRecordStore(OperationContext* opCtx, std::string_view ident) override;
    RecordStore* getRecordStore(std::string_view ident) override;
    Status createSortedDataInterface(OperationContext* opCtx,
                                     std::string_view ident,
                                     Ordering ordering,
                                     bool unique) override;
    SortedDataInterface* getSortedDataInterface(std::string_view ident) override;
    Status dropIdent(OperationContext* opCtx, std::string_view ident) override;
    std::vector<std::string> getAllIdents() const override;

protected:
    // The table classes; a subclass can supply its own.
    virtual std::unique_ptr<EphemeralRecordStore> makeRecordStore(const std::string& ident);
    virtual std::unique_ptr<EphemeralSortedDataInterface> makeSortedDataInterface(const std::string& ident,
                                                                                  Ordering ordering,
                                                                                  bool unique);

    // The caller holds mutex_.
    bool hasIdent(std::string_view ident) const;

    mutable std::mutex mutex_;
    std::map<std::string, std::unique_ptr<EphemeralRecordStore>, std::less<>> recordStores_;
    std::map<std::string, std::unique_ptr<EphemeralSortedDataInterface>, std::less<>> sortedDataInterfaces_;
};

} // namespace mongo
