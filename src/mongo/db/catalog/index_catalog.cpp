#include "mongo/db/catalog/index_catalog.h"

#include <algorithm>

#include "mongo/db/repl/oplog.h"
#include "mongo/db/service_context.h"
#include "mongo/db/storage/write_unit_of_work.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

// MongoDB's limit, including the _id index.
constexpr int kMaxNumIndexesAllowed = 64;

// The keys of `left` that are not in `right`.
KeyStringSet difference(const KeyStringSet& left, const KeyStringSet& right) {
    KeyStringSet out;
    for (const auto& [keyString, key] : left) {
        if (right.find(keyString) == right.end()) {
            out.emplace(keyString, key);
        }
    }
    return out;
}

} // namespace

IndexCatalogEntry::IndexCatalogEntry(const NamespaceString& nss, BSONObj spec, SortedDataInterface* sorted)
    : descriptor_(std::move(spec)),
      accessMethod_(nss, &descriptor_, sorted),
      multikeyPaths_(descriptor_.fieldNames().size()) {}

void IndexCatalogEntry::setMultikey(const MultikeyPaths& paths) {
    for (std::size_t i = 0; i < paths.size(); ++i) {
        if (!paths[i].empty()) {
            multikey_ = true;
            multikeyPaths_[i].insert(paths[i].begin(), paths[i].end());
        }
    }
}

Status IndexCatalog::checkSpecAgainstExisting(const BSONObj& spec) const {
    const IndexDescriptor candidate(spec);
    if (const IndexCatalogEntry* existing = findIndexByName(candidate.indexName())) {
        const BSONObj& existingSpec = existing->descriptor()->infoObj();
        switch (candidate.compareIndexOptions(*existing->descriptor())) {
            case IndexDescriptor::Comparison::kDifferent:
                return Status(ErrorCodes::IndexKeySpecsConflict,
                              "An existing index has the same name as the requested index. When index names are "
                              "not specified, they are auto generated and can cause conflicts. Please refer to our "
                              "documentation. Requested index: " +
                                  spec.toString() + ", existing index: " + existingSpec.toString());
            case IndexDescriptor::Comparison::kEquivalent:
                return Status(ErrorCodes::IndexOptionsConflict,
                              "An equivalent index already exists with the same name but different options. "
                              "Requested index: " +
                                  spec.toString() + ", existing index: " + existingSpec.toString());
            case IndexDescriptor::Comparison::kIdentical:
                return Status(ErrorCodes::IndexAlreadyExists,
                              "Identical index already exists: " + candidate.indexName());
        }
    }
    for (const IndexCatalogEntry* existing : findIndexesByKeyPattern(candidate.keyPattern())) {
        if (candidate.compareIndexOptions(*existing->descriptor()) == IndexDescriptor::Comparison::kEquivalent) {
            return Status(ErrorCodes::IndexOptionsConflict,
                          "An equivalent index already exists with a different name and options. Requested index: " +
                              spec.toString() + ", existing index: " + existing->descriptor()->infoObj().toString());
        }
        return Status(ErrorCodes::IndexOptionsConflict,
                      "Index already exists with a different name: " + existing->descriptor()->indexName());
    }
    if (candidate.isIdIndex() && candidate.isSparse()) {
        return Status(ErrorCodes::CannotCreateIndex, "_id index cannot be sparse");
    }
    if (numIndexes() >= kMaxNumIndexesAllowed) {
        return Status(ErrorCodes::CannotCreateIndex,
                      "add index fails, too many indexes for " + nss_.ns() + " key:" + candidate.keyPattern().toString());
    }
    return Status::OK();
}

Status IndexCatalog::createIndex(OperationContext* opCtx, const BSONObj& spec) {
    ServiceContext* service = opCtx->getServiceContext();
    KVEngine* engine = service->getStorageEngine();
    const BSONObj keyPattern = spec["key"].embeddedObject();
    const bool unique = spec["unique"].trueValue() || IndexDescriptor::isIdIndexPattern(keyPattern);

    WriteUnitOfWork wuow(opCtx);
    const std::string ident = service->newIndexIdent();
    if (Status status = engine->createSortedDataInterface(opCtx, ident, Ordering::make(keyPattern), unique);
        !status.isOK()) {
        return status;
    }
    auto entry = std::make_shared<IndexCatalogEntry>(nss_, spec, engine->getSortedDataInterface(ident));
    IndexAccessMethod* accessMethod = entry->accessMethod();

    // Index every existing document. MongoDB builds large indexes in the background with an
    // external sort; inserting one document at a time is enough here.
    auto cursor = recordStore_->getCursor(opCtx);
    while (auto record = cursor->next()) {
        const BSONObj doc = record->data.toBson();
        MultikeyPaths paths;
        KeyStringSet keys;
        try {
            keys = accessMethod->getKeys(doc, &paths);
        } catch (const DBException& exception) {
            return exception.toStatus();
        }
        if (Status status = accessMethod->checkDuplicates(opCtx, keys, record->id); !status.isOK()) {
            return status;
        }
        accessMethod->insertKeys(opCtx, keys, record->id);
        entry->setMultikey(paths);
    }

    entries_.push_back(entry);
    opCtx->recoveryUnit()->onRollback([this, added = entry.get()] {
        entries_.erase(std::find_if(entries_.begin(), entries_.end(), [&](const auto& e) { return e.get() == added; }));
    });
    service->getDurableCatalog()->addIndex(opCtx, nss_, spec, ident);
    repl::OpObserver::onCreateIndex(opCtx, nss_, spec);
    wuow.commit();
    return Status::OK();
}

void IndexCatalog::addExistingIndex(OperationContext* opCtx, const BSONObj& spec, SortedDataInterface* sorted) {
    auto entry = std::make_shared<IndexCatalogEntry>(nss_, spec, sorted);
    // Multikeyness is not stored; one pass over the documents finds it again.
    auto cursor = recordStore_->getCursor(opCtx);
    while (auto record = cursor->next()) {
        MultikeyPaths paths;
        entry->accessMethod()->getKeys(record->data.toBson(), &paths);
        entry->setMultikey(paths);
    }
    entries_.push_back(std::move(entry));
}

Status IndexCatalog::dropIndex(OperationContext* opCtx, const std::string& name) {
    const auto it = std::find_if(entries_.begin(), entries_.end(), [&](const auto& entry) {
        return entry->descriptor()->indexName() == name;
    });
    if (it == entries_.end()) {
        return Status(ErrorCodes::IndexNotFound, "index not found with name [" + name + "]");
    }
    WriteUnitOfWork wuow(opCtx);
    const std::string& ident = (*it)->accessMethod()->getSortedDataInterface()->ident();
    if (Status status = opCtx->getServiceContext()->getStorageEngine()->dropIdent(opCtx, ident); !status.isOK()) {
        return status;
    }
    const auto position = it - entries_.begin();
    std::shared_ptr<IndexCatalogEntry> removed = std::move(*it);
    entries_.erase(it);
    opCtx->recoveryUnit()->onRollback(
        [this, position, removed] { entries_.insert(entries_.begin() + position, removed); });
    opCtx->getServiceContext()->getDurableCatalog()->removeIndex(opCtx, nss_, name);
    repl::OpObserver::onDropIndex(opCtx, nss_, name);
    wuow.commit();
    return Status::OK();
}

const IndexCatalogEntry* IndexCatalog::findIndexByName(std::string_view name) const {
    for (const auto& entry : entries_) {
        if (entry->descriptor()->indexName() == name) {
            return entry.get();
        }
    }
    return nullptr;
}

std::vector<const IndexCatalogEntry*> IndexCatalog::findIndexesByKeyPattern(const BSONObj& keyPattern) const {
    std::vector<const IndexCatalogEntry*> found;
    for (const auto& entry : entries_) {
        if (entry->descriptor()->keyPattern().woCompare(keyPattern) == 0) {
            found.push_back(entry.get());
        }
    }
    return found;
}

const IndexCatalogEntry* IndexCatalog::findIdIndex() const {
    for (const auto& entry : entries_) {
        if (entry->descriptor()->isIdIndex()) {
            return entry.get();
        }
    }
    return nullptr;
}

std::vector<const IndexCatalogEntry*> IndexCatalog::getEntries() const {
    std::vector<const IndexCatalogEntry*> entries;
    for (const auto& entry : entries_) {
        entries.push_back(entry.get());
    }
    return entries;
}

Status IndexCatalog::indexRecord(OperationContext* opCtx, const BSONObj& doc, const RecordId& recordId) {
    std::vector<KeyStringSet> keysPerIndex;
    std::vector<MultikeyPaths> pathsPerIndex(entries_.size());
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        IndexAccessMethod* accessMethod = entries_[i]->accessMethod();
        try {
            keysPerIndex.push_back(accessMethod->getKeys(doc, &pathsPerIndex[i]));
        } catch (const DBException& exception) {
            return exception.toStatus();
        }
        if (Status status = accessMethod->checkDuplicates(opCtx, keysPerIndex[i], recordId); !status.isOK()) {
            return status;
        }
    }
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        entries_[i]->accessMethod()->insertKeys(opCtx, keysPerIndex[i], recordId);
        entries_[i]->setMultikey(pathsPerIndex[i]);
    }
    return Status::OK();
}

Status IndexCatalog::updateRecord(OperationContext* opCtx,
                                  const BSONObj& oldDoc,
                                  const BSONObj& newDoc,
                                  const RecordId& recordId) {
    // Only the keys that actually change are written: updating an unindexed field costs no index work.
    std::vector<KeyStringSet> removedPerIndex;
    std::vector<KeyStringSet> addedPerIndex;
    std::vector<MultikeyPaths> pathsPerIndex(entries_.size());
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        IndexAccessMethod* accessMethod = entries_[i]->accessMethod();
        KeyStringSet oldKeys;
        KeyStringSet newKeys;
        try {
            oldKeys = accessMethod->getKeys(oldDoc, nullptr);
            newKeys = accessMethod->getKeys(newDoc, &pathsPerIndex[i]);
        } catch (const DBException& exception) {
            return exception.toStatus();
        }
        removedPerIndex.push_back(difference(oldKeys, newKeys));
        addedPerIndex.push_back(difference(newKeys, oldKeys));
        if (Status status = accessMethod->checkDuplicates(opCtx, addedPerIndex[i], recordId); !status.isOK()) {
            return status;
        }
    }
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        IndexAccessMethod* accessMethod = entries_[i]->accessMethod();
        accessMethod->removeKeys(opCtx, removedPerIndex[i], recordId);
        accessMethod->insertKeys(opCtx, addedPerIndex[i], recordId);
        entries_[i]->setMultikey(pathsPerIndex[i]);
    }
    return Status::OK();
}

void IndexCatalog::unindexRecord(OperationContext* opCtx, const BSONObj& doc, const RecordId& recordId) {
    for (const auto& entry : entries_) {
        IndexAccessMethod* accessMethod = entry->accessMethod();
        accessMethod->removeKeys(opCtx, accessMethod->getKeys(doc, nullptr), recordId);
    }
}

} // namespace mongo
