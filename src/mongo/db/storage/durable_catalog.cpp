#include "mongo/db/storage/durable_catalog.h"

#include <algorithm>

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

BSONObj toBSON(const DurableCatalog::Entry& entry) {
    BSONObjBuilder builder;
    builder.append("ns", entry.nss.ns());
    builder.append("ident", entry.ident);
    BSONArrayBuilder indexes(builder.subarrayStart("indexes"));
    for (const DurableCatalog::Index& index : entry.indexes) {
        indexes.append(BSON("spec" << index.spec << "ident" << index.ident));
    }
    indexes.done();
    return builder.obj();
}

DurableCatalog::Entry fromBSON(const BSONObj& doc) {
    DurableCatalog::Entry entry{NamespaceString(doc["ns"].str()), doc["ident"].str(), {}};
    for (const BSONElement& index : doc["indexes"].embeddedObject()) {
        const BSONObj indexDoc = index.embeddedObject();
        entry.indexes.push_back(DurableCatalog::Index{indexDoc["spec"].embeddedObject().getOwned(), indexDoc["ident"].str()});
    }
    return entry;
}

} // namespace

std::vector<DurableCatalog::Entry> DurableCatalog::getAllEntries(OperationContext* opCtx) const {
    std::vector<Entry> entries;
    auto cursor = recordStore_->getCursor(opCtx);
    while (auto record = cursor->next()) {
        entries.push_back(fromBSON(record->data.toBson()));
    }
    return entries;
}

void DurableCatalog::addCollection(OperationContext* opCtx, const NamespaceString& nss, const std::string& ident) {
    const BSONObj doc = toBSON(Entry{nss, ident, {}});
    uassertStatusOK(recordStore_->insertRecord(opCtx, doc.objdata(), doc.objsize()).getStatus());
}

void DurableCatalog::removeCollection(OperationContext* opCtx, const NamespaceString& nss) {
    recordStore_->deleteRecord(opCtx, find(opCtx, nss).id);
}

void DurableCatalog::addIndex(OperationContext* opCtx,
                              const NamespaceString& nss,
                              const BSONObj& spec,
                              const std::string& ident) {
    Found found = find(opCtx, nss);
    found.entry.indexes.push_back(Index{spec.getOwned(), ident});
    update(opCtx, found);
}

void DurableCatalog::removeIndex(OperationContext* opCtx, const NamespaceString& nss, const std::string& indexName) {
    Found found = find(opCtx, nss);
    auto& indexes = found.entry.indexes;
    indexes.erase(std::remove_if(indexes.begin(), indexes.end(),
                                 [&](const Index& index) { return index.spec["name"].str() == indexName; }),
                  indexes.end());
    update(opCtx, found);
}

DurableCatalog::Found DurableCatalog::find(OperationContext* opCtx, const NamespaceString& nss) const {
    // A scan: there are few collections, and only DDL looks entries up.
    auto cursor = recordStore_->getCursor(opCtx);
    while (auto record = cursor->next()) {
        const BSONObj doc = record->data.toBson();
        if (doc["ns"].str() == nss.ns()) {
            return Found{record->id, fromBSON(doc)};
        }
    }
    msgasserted(ErrorCodes::InternalError, "no durable catalog entry for " + nss.ns());
}

void DurableCatalog::update(OperationContext* opCtx, const Found& found) {
    const BSONObj doc = toBSON(found.entry);
    uassertStatusOK(recordStore_->updateRecord(opCtx, found.id, doc.objdata(), doc.objsize()));
}

} // namespace mongo
