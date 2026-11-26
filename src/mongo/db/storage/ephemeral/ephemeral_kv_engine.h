#pragma once

#include <map>
#include <memory>
#include <string>

#include "mongo/db/storage/ephemeral/ephemeral_record_store.h"
#include "mongo/db/storage/kv/kv_engine.h"

namespace mongo {

// A KVEngine that keeps every table in memory; nothing survives a restart. Persistence comes in
// Step 16.
class EphemeralKVEngine : public KVEngine {
public:
    std::unique_ptr<RecoveryUnit> newRecoveryUnit() override;
    Status createRecordStore(OperationContext* opCtx, std::string_view ident) override;
    RecordStore* getRecordStore(std::string_view ident) override;
    Status dropIdent(OperationContext* opCtx, std::string_view ident) override;
    std::vector<std::string> getAllIdents() const override;

private:
    std::map<std::string, std::unique_ptr<EphemeralRecordStore>, std::less<>> recordStores_;
};

} // namespace mongo
