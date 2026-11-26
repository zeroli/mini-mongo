#include "mongo/db/service_context.h"

#include <algorithm>
#include <cctype>

#include "mongo/db/concurrency/d_concurrency.h"
#include "mongo/db/storage/write_unit_of_work.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

// 7 for "collection-7"; -1 for idents without a number such as "_mdb_catalog".
long long identNumber(const std::string& ident) {
    const auto dash = ident.rfind('-');
    if (dash == std::string::npos || dash + 1 == ident.size() ||
        !std::all_of(ident.begin() + static_cast<long>(dash) + 1, ident.end(),
                     [](unsigned char c) { return std::isdigit(c) != 0; })) {
        return -1;
    }
    return std::stoll(ident.substr(dash + 1));
}

} // namespace

ServiceContext::ServiceContext(std::unique_ptr<KVEngine> storageEngine) : storageEngine_(std::move(storageEngine)) {
    auto opCtx = makeOperationContext();
    WriteUnitOfWork wuow(opCtx.get());
    if (!storageEngine_->getRecordStore(DurableCatalog::kIdent)) {
        uassertStatusOK(storageEngine_->createRecordStore(opCtx.get(), DurableCatalog::kIdent));
    }
    durableCatalog_ = std::make_unique<DurableCatalog>(storageEngine_->getRecordStore(DurableCatalog::kIdent));

    // MongoDB's StorageEngineImpl::loadCatalog: the engine has recovered its tables; now the
    // catalog says which collection and index each table belongs to.
    for (const DurableCatalog::Entry& entry : durableCatalog_->getAllEntries(opCtx.get())) {
        RecordStore* recordStore = storageEngine_->getRecordStore(entry.ident);
        invariant(recordStore);
        auto collection = std::make_shared<Collection>(entry.nss, recordStore);
        for (const DurableCatalog::Index& index : entry.indexes) {
            SortedDataInterface* sorted = storageEngine_->getSortedDataInterface(index.ident);
            invariant(sorted);
            collection->getIndexCatalog()->addExistingIndex(opCtx.get(), index.spec, sorted);
        }
        catalog_.registerCollection(opCtx.get(), std::move(collection));
    }
    wuow.commit();

    // New tables must not reuse the name of an existing one.
    long long maxIdent = -1;
    for (const std::string& ident : storageEngine_->getAllIdents()) {
        maxIdent = std::max(maxIdent, identNumber(ident));
    }
    nextIdent_ = maxIdent + 1;
}

void ServiceContext::checkpoint() {
    auto opCtx = makeOperationContext();
    Lock::GlobalLock globalLock(opCtx.get(), MODE_S);
    storageEngine_->checkpoint();
}

} // namespace mongo
