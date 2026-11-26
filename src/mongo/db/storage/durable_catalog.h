#pragma once

#include <string>
#include <vector>

#include "mongo/bson/bsonobj.h"
#include "mongo/db/namespace_string.h"
#include "mongo/db/operation_context.h"
#include "mongo/db/record_id.h"
#include "mongo/db/storage/record_store.h"

namespace mongo {

// The durable list of collections and their indexes (MongoDB's _mdb_catalog). One document per
// collection in an ordinary table of the storage engine:
//
//     {ns: "test.users", ident: "collection-0", indexes: [{spec: {v: 2, key: {_id: 1}, name: "_id_"},
//                                                          ident: "index-1"}]}
//
// Because it is a table, its changes are journaled and checkpointed like any data, in the same
// unit of work as the DDL they describe: after a crash, the catalog and the tables agree.
class DurableCatalog {
public:
    static constexpr const char* kIdent = "_mdb_catalog";

    struct Index {
        BSONObj spec;
        std::string ident;
    };

    struct Entry {
        NamespaceString nss;
        std::string ident;
        std::vector<Index> indexes;
    };

    explicit DurableCatalog(RecordStore* recordStore) : recordStore_(recordStore) {}

    std::vector<Entry> getAllEntries(OperationContext* opCtx) const;

    void addCollection(OperationContext* opCtx, const NamespaceString& nss, const std::string& ident);
    void removeCollection(OperationContext* opCtx, const NamespaceString& nss);

    void addIndex(OperationContext* opCtx, const NamespaceString& nss, const BSONObj& spec, const std::string& ident);
    void removeIndex(OperationContext* opCtx, const NamespaceString& nss, const std::string& indexName);

private:
    struct Found {
        RecordId id;
        Entry entry;
    };

    // The entry of `nss`, which must exist.
    Found find(OperationContext* opCtx, const NamespaceString& nss) const;
    void update(OperationContext* opCtx, const Found& found);

    RecordStore* recordStore_;
};

} // namespace mongo
