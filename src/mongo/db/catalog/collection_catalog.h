#pragma once

#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "mongo/db/catalog/collection.h"
#include "mongo/db/namespace_string.h"
#include "mongo/db/operation_context.h"

namespace mongo {

// The in-memory registry of all collections, keyed by namespace. Changes are transactional:
// registering or deregistering inside a WriteUnitOfWork is undone if the unit aborts.
//
// MongoDB's catalog is an immutable, copy-on-write structure keyed by UUID so that readers never
// block; mini-mongo uses a plain map until concurrency arrives in Step 15.
class CollectionCatalog {
public:
    // The catalog of the operation's ServiceContext.
    static CollectionCatalog* get(OperationContext* opCtx);

    // nullptr if the collection does not exist.
    Collection* lookupCollectionByNamespace(const NamespaceString& nss) const;

    void registerCollection(OperationContext* opCtx, std::shared_ptr<Collection> collection);
    void deregisterCollection(OperationContext* opCtx, const NamespaceString& nss);

    // Databases that contain at least one collection, sorted.
    std::vector<std::string> getAllDbNames() const;

    std::vector<NamespaceString> getAllCollectionNamesFromDb(std::string_view db) const;

private:
    std::map<NamespaceString, std::shared_ptr<Collection>> collections_;
};

} // namespace mongo
