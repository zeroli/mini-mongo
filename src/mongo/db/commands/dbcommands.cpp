#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/catalog/collection_catalog.h"
#include "mongo/db/catalog/create_collection.h"
#include "mongo/db/commands.h"
#include "mongo/db/commands/command_groups.h"
#include "mongo/db/concurrency/d_concurrency.h"
#include "mongo/db/matcher/expression_parser.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

using command_helpers::checkKnownFields;

void runCreateCommand(OperationContext* opCtx, const OpMsgRequest& request, BSONObjBuilder&) {
    checkKnownFields("create", request.body, {});
    const NamespaceString nss = command_helpers::parseNsCollectionRequired(request.getDatabase(), request.body);
    command_helpers::checkCanWrite(opCtx, nss);
    uassertStatusOK(createCollection(opCtx, nss));
}

void runDropCommand(OperationContext* opCtx, const OpMsgRequest& request, BSONObjBuilder& result) {
    checkKnownFields("drop", request.body, {});
    const NamespaceString nss = command_helpers::parseNsCollectionRequired(request.getDatabase(), request.body);
    command_helpers::checkCanWrite(opCtx, nss);
    // Held across the lookup and the drop, so nIndexesWas belongs to the dropped collection.
    Lock::DBLock dbLock(opCtx, nss.db(), MODE_X);
    const Collection* collection = CollectionCatalog::get(opCtx)->lookupCollectionByNamespace(nss);
    uassert(ErrorCodes::NamespaceNotFound, "ns not found", collection);
    const int numIndexes = collection->getIndexCatalog()->numIndexes();
    uassertStatusOK(dropCollection(opCtx, nss));
    result.append("nIndexesWas", numIndexes);
    result.append("ns", nss.ns());
}

void runDropDatabaseCommand(OperationContext* opCtx, const OpMsgRequest& request, BSONObjBuilder& result) {
    checkKnownFields("dropDatabase", request.body, {});
    const std::string db = request.getDatabase();
    command_helpers::checkCanWrite(opCtx, NamespaceString(db, "$cmd"));
    uassertStatusOK(dropDatabase(opCtx, db));
    result.append("dropped", db);
}

// {listCollections: 1, filter: {...}, nameOnly: true}: one document per collection, which the
// filter is applied to, e.g. {filter: {name: /^a/}}.
void runListCollectionsCommand(OperationContext* opCtx, const OpMsgRequest& request, BSONObjBuilder& result) {
    const BSONObj& body = request.body;
    checkKnownFields("listCollections", body, {"filter", "nameOnly", "cursor", "authorizedCollections"});
    const std::string db = request.getDatabase();
    const BSONElement filterElement = body["filter"];
    uassert(ErrorCodes::TypeMismatch, "BSON field 'listCollections.filter' must be an object",
            filterElement.eoo() || filterElement.type() == Object);
    const auto filter = uassertStatusOK(
        MatchExpressionParser::parse(filterElement.eoo() ? BSONObj() : filterElement.embeddedObject()));
    const bool nameOnly = body["nameOnly"].trueValue();

    std::vector<BSONObj> batch;
    // No collection of the database can be created or dropped meanwhile; that needs MODE_X.
    Lock::DBLock dbLock(opCtx, db, MODE_IS);
    CollectionCatalog* catalog = CollectionCatalog::get(opCtx);
    for (const NamespaceString& nss : catalog->getAllCollectionNamesFromDb(db)) {
        BSONObjBuilder entry;
        entry.append("name", nss.coll());
        entry.append("type", "collection");
        if (!nameOnly) {
            entry.append("options", BSONObj());
            entry.append("info", BSON("readOnly" << false << "uuid" << catalog->lookupCollectionByNamespace(nss)->uuid()));
            if (const IndexCatalogEntry* idIndex =
                    catalog->lookupCollectionByNamespace(nss)->getIndexCatalog()->findIdIndex()) {
                entry.append("idIndex", idIndex->descriptor()->infoObj());
            }
        }
        BSONObj doc = entry.obj();
        if (filter->matchesBSON(doc)) {
            batch.push_back(std::move(doc));
        }
    }
    command_helpers::appendCursorResponse(result, 0, db + ".$cmd.listCollections", batch, true);
}

void runListDatabasesCommand(OperationContext* opCtx, const OpMsgRequest& request, BSONObjBuilder& result) {
    checkKnownFields("listDatabases", request.body, {"nameOnly", "filter", "authorizedDatabases"});
    const bool nameOnly = request.body["nameOnly"].trueValue();
    CollectionCatalog* catalog = CollectionCatalog::get(opCtx);
    long long totalSize = 0;
    BSONArrayBuilder databases(result.subarrayStart("databases"));
    for (const std::string& db : catalog->getAllDbNames()) {
        // One database at a time, so listDatabases never blocks the whole server.
        Lock::DBLock dbLock(opCtx, db, MODE_IS);
        const std::vector<NamespaceString> collections = catalog->getAllCollectionNamesFromDb(db);
        if (collections.empty()) {
            continue;  // Dropped after getAllDbNames().
        }
        long long size = 0;
        for (const NamespaceString& nss : collections) {
            Lock::CollectionLock collectionLock(opCtx, nss, MODE_IS);
            size += catalog->lookupCollectionByNamespace(nss)->dataSize(opCtx);
        }
        totalSize += size;
        if (nameOnly) {
            databases.append(BSON("name" << db));
        } else {
            databases.append(BSON("name" << db << "sizeOnDisk" << size << "empty" << false));
        }
    }
    databases.done();
    if (!nameOnly) {
        result.append("totalSize", totalSize);
        result.append("totalSizeMb", totalSize / (1024 * 1024));
    }
}

} // namespace

void registerDatabaseCommands(CommandRegistry& registry) {
    registry.add("create", "create a collection", runCreateCommand);
    registry.add("drop", "drop a collection and its indexes", runDropCommand);
    registry.add("dropDatabase", "drop the current database", runDropDatabaseCommand);
    registry.add("listCollections", "the collections of the current database", runListCollectionsCommand);
    registry.add("listDatabases", "every database with its size", runListDatabasesCommand, {}, true);
}

} // namespace mongo
