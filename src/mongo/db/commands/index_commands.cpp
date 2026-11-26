#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/catalog/create_indexes.h"
#include "mongo/db/commands.h"
#include "mongo/db/commands/command_groups.h"
#include "mongo/db/db_raii.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

using command_helpers::checkKnownFields;

// Copies every field of a command-function reply except "ok", which the entry point adds.
void appendWithoutOk(BSONObjBuilder& result, const BSONObj& reply) {
    for (const BSONElement& field : reply) {
        if (field.fieldNameStringData() != "ok") {
            result.append(field);
        }
    }
}

void runCreateIndexesCommand(OperationContext* opCtx, const OpMsgRequest& request, BSONObjBuilder& result) {
    checkKnownFields("createIndexes", request.body, {"indexes", "commitQuorum"});
    const NamespaceString nss = command_helpers::parseNsCollectionRequired(request.getDatabase(), request.body);
    command_helpers::checkCanWrite(opCtx, nss);
    const std::vector<BSONObj> specs = request.getObjects("createIndexes", "indexes", true);
    appendWithoutOk(result, uassertStatusOK(createIndexes(opCtx, nss, specs)));
}

void runDropIndexesCommand(OperationContext* opCtx, const OpMsgRequest& request, BSONObjBuilder& result) {
    checkKnownFields("dropIndexes", request.body, {"index"});
    const NamespaceString nss = command_helpers::parseNsCollectionRequired(request.getDatabase(), request.body);
    command_helpers::checkCanWrite(opCtx, nss);
    const BSONElement index = request.body["index"];
    uassert(40414, "BSON field 'dropIndexes.index' is missing but a required field", !index.eoo());
    appendWithoutOk(result, uassertStatusOK(dropIndexes(opCtx, nss, index)));
}

void runListIndexesCommand(OperationContext* opCtx, const OpMsgRequest& request, BSONObjBuilder& result) {
    checkKnownFields("listIndexes", request.body, {"cursor"});
    const NamespaceString nss = command_helpers::parseNsCollectionRequired(request.getDatabase(), request.body);
    AutoGetCollection autoCollection(opCtx, nss, MODE_IS);
    const Collection* collection = autoCollection.getCollection();
    uassert(ErrorCodes::NamespaceNotFound, "ns does not exist: " + nss.ns(), collection);
    std::vector<BSONObj> specs;
    for (const IndexCatalogEntry* entry : collection->getIndexCatalog()->getEntries()) {
        specs.push_back(entry->descriptor()->infoObj());
    }
    command_helpers::appendCursorResponse(
        result, 0, std::string(nss.db()) + ".$cmd.listIndexes." + std::string(nss.coll()), specs, true);
}

} // namespace

void registerIndexCommands(CommandRegistry& registry) {
    registry.add("createIndexes", "build indexes", runCreateIndexesCommand);
    registry.add("dropIndexes", "drop indexes by name, key pattern or \"*\"", runDropIndexesCommand, {"deleteIndexes"});
    registry.add("listIndexes", "the index specs of a collection", runListIndexesCommand);
}

} // namespace mongo
