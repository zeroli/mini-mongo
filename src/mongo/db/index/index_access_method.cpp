#include "mongo/db/index/index_access_method.h"

#include <vector>

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/storage/key_string.h"

namespace mongo {

IndexAccessMethod::IndexAccessMethod(NamespaceString nss,
                                     const IndexDescriptor* descriptor,
                                     SortedDataInterface* sorted)
    : nss_(std::move(nss)),
      descriptor_(descriptor),
      sorted_(sorted),
      keyGenerator_(descriptor->fieldNames(), descriptor->isSparse()) {}

KeyStringSet IndexAccessMethod::getKeys(const BSONObj& doc, MultikeyPaths* multikeyPaths) const {
    std::vector<BSONObj> keys;
    keyGenerator_.getKeys(doc, &keys, multikeyPaths);
    KeyStringSet keyStrings;
    for (const BSONObj& key : keys) {
        keyStrings.emplace(key_string::encode(key, descriptor_->ordering()), key);
    }
    return keyStrings;
}

Status IndexAccessMethod::checkDuplicates(OperationContext* opCtx,
                                          const KeyStringSet& keys,
                                          const RecordId& recordId) const {
    if (!descriptor_->unique()) {
        return Status::OK();
    }
    for (const auto& [keyString, key] : keys) {
        if (!sorted_->dupKeyCheck(opCtx, key_string::withRecordId(keyString, recordId)).isOK()) {
            return buildDupKeyErrorStatus(key);
        }
    }
    return Status::OK();
}

void IndexAccessMethod::insertKeys(OperationContext* opCtx, const KeyStringSet& keys, const RecordId& recordId) {
    for (const auto& [keyString, key] : keys) {
        sorted_->insert(opCtx, key_string::withRecordId(keyString, recordId), key);
    }
}

void IndexAccessMethod::removeKeys(OperationContext* opCtx, const KeyStringSet& keys, const RecordId& recordId) {
    for (const auto& [keyString, key] : keys) {
        sorted_->unindex(opCtx, key_string::withRecordId(keyString, recordId));
    }
}

std::optional<RecordId> IndexAccessMethod::findSingle(OperationContext* opCtx, const BSONObj& key) const {
    return sorted_->findLoc(opCtx, key_string::encode(key, descriptor_->ordering()));
}

Status IndexAccessMethod::buildDupKeyErrorStatus(const BSONObj& key) const {
    // Put the key pattern's field names back on the key values.
    BSONObjBuilder named;
    BSONObjIterator values(key);
    for (const std::string& field : descriptor_->fieldNames()) {
        named.appendAs(values.next(), field);
    }
    return Status(ErrorCodes::DuplicateKey,
                  "E11000 duplicate key error collection: " + nss_.ns() + " index: " + descriptor_->indexName() +
                      " dup key: " + named.obj().toString());
}

} // namespace mongo
