#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/catalog/collection_catalog.h"
#include "mongo/db/commands.h"
#include "mongo/db/commands/command_groups.h"
#include "mongo/db/cursor_manager.h"
#include "mongo/db/pipeline/pipeline.h"
#include "mongo/db/query/canonical_query.h"
#include "mongo/db/query/find.h"
#include "mongo/db/query/get_executor.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

using command_helpers::appendCursorResponse;
using command_helpers::checkKnownFields;

void runFindCommand(OperationContext* opCtx, const OpMsgRequest& request, BSONObjBuilder& result) {
    const FindCommandRequest find = uassertStatusOK(FindCommandRequest::parse(request.getDatabase(), request.body));
    const CursorResponse response = uassertStatusOK(runFind(opCtx, find));
    appendCursorResponse(result, response.cursorId, response.nss.ns(), response.batch, true);
}

void runGetMoreCommand(OperationContext* opCtx, const OpMsgRequest& request, BSONObjBuilder& result) {
    const BSONObj& body = request.body;
    checkKnownFields("getMore", body, {"collection", "batchSize", "maxTimeMS"});
    const BSONElement id = body.firstElement();
    uassert(ErrorCodes::TypeMismatch,
            std::string("BSON field 'getMore.getMore' is the wrong type '") + typeName(id.type()) +
                "', expected type 'long'",
            id.type() == NumberLong);
    const BSONElement collection = body["collection"];
    uassert(40414, "BSON field 'getMore.collection' is missing but a required field", !collection.eoo());
    uassert(ErrorCodes::TypeMismatch, "BSON field 'getMore.collection' must be a string", collection.type() == String);
    std::optional<long long> batchSize;
    if (const BSONElement size = body["batchSize"]; !size.eoo()) {
        uassert(ErrorCodes::TypeMismatch, "BSON field 'getMore.batchSize' must be a number", size.isNumber());
        batchSize = size.numberLong();
    }
    const NamespaceString nss(request.getDatabase(), collection.valueStringData());
    const CursorResponse response = uassertStatusOK(runGetMore(opCtx, nss, id.Long(), batchSize));
    appendCursorResponse(result, response.cursorId, nss.ns(), response.batch, false);
}

void runKillCursorsCommand(OperationContext* opCtx, const OpMsgRequest& request, BSONObjBuilder& result) {
    const BSONObj& body = request.body;
    checkKnownFields("killCursors", body, {"cursors"});
    command_helpers::parseNsCollectionRequired(request.getDatabase(), body);
    const BSONElement cursors = body["cursors"];
    uassert(40414, "BSON field 'killCursors.cursors' is missing but a required field", !cursors.eoo());
    uassert(ErrorCodes::TypeMismatch, "BSON field 'killCursors.cursors' must be an array", cursors.type() == Array);
    BSONArrayBuilder killed;
    BSONArrayBuilder notFound;
    for (const BSONElement& id : cursors.embeddedObject()) {
        uassert(ErrorCodes::TypeMismatch, "cursor ids must be NumberLong", id.type() == NumberLong);
        (killCursor(opCtx, id.Long()) ? killed : notFound).append(id.Long());
    }
    result.appendArray("cursorsKilled", killed.arr());
    result.appendArray("cursorsNotFound", notFound.arr());
    result.appendArray("cursorsAlive", BSONObj());
    result.appendArray("cursorsUnknown", BSONObj());
}

// {explain: {find: ...}, verbosity: "executionStats"}. Runs the plan, so the plan the multi-planner
// picks and the statistics are real.
void explainFind(OperationContext* opCtx, FindCommandRequest find, bool withStats, BSONObjBuilder& result) {
    find.batchSize.reset();
    auto query = uassertStatusOK(CanonicalQuery::canonicalize(std::move(find)));
    const BSONObj parsedQuery = query->root()->serialize();
    const NamespaceString nss = query->nss();
    const Collection* collection = CollectionCatalog::get(opCtx)->lookupCollectionByNamespace(nss);
    auto executor = getExecutorFind(opCtx, collection, std::move(query));
    long long returned = 0;
    BSONObj doc;
    while (executor->getNext(&doc) == PlanExecutor::ADVANCED) {
        ++returned;
    }
    {
        BSONObjBuilder planner(result.subobjStart("queryPlanner"));
        planner.append("namespace", nss.ns());
        planner.append("parsedQuery", parsedQuery);
        for (const BSONElement& field : executor->explainQueryPlanner()) {
            planner.append(field);
        }
    }
    if (withStats) {
        BSONObjBuilder stats(result.subobjStart("executionStats"));
        stats.append("nReturned", returned);
        stats.append("executionStages", executor->explain());
    }
}

void runExplainCommand(OperationContext* opCtx, const OpMsgRequest& request, BSONObjBuilder& result) {
    const BSONObj& body = request.body;
    checkKnownFields("explain", body, {"verbosity"});
    const BSONElement inner = body.firstElement();
    uassert(ErrorCodes::TypeMismatch, "explain command requires a nested object", inner.type() == Object);
    const BSONElement verbosity = body["verbosity"];
    const std::string mode = verbosity.eoo() ? "allPlansExecution" : verbosity.str();
    uassert(ErrorCodes::BadValue, "Enumeration value '" + mode + "' for field 'explain.verbosity' is not a valid value.",
            mode == "queryPlanner" || mode == "executionStats" || mode == "allPlansExecution");

    const BSONObj command = inner.embeddedObject();
    uassert(ErrorCodes::FailedToParse, "explain command requires a nested object", !command.isEmpty());
    const std::string_view name = command.firstElement().fieldNameStringData();
    const std::string db = request.getDatabase();
    if (name == "find") {
        explainFind(opCtx, uassertStatusOK(FindCommandRequest::parse(db, command)), mode != "queryPlanner", result);
    } else if (name == "aggregate") {
        const NamespaceString nss = command_helpers::parseNsCollectionRequired(db, command);
        const BSONObj explained = uassertStatusOK(explainAggregate(opCtx, nss, command["pipeline"]));
        result.append(explained["stages"]);
    } else {
        uassert(ErrorCodes::CommandNotFound, "Explain failed due to unknown command: " + std::string(name),
                globalCommandRegistry().findCommand(name));
        uasserted(ErrorCodes::NotImplemented, "mini-mongo cannot explain '" + std::string(name) + "'");
    }
}

} // namespace

void registerQueryCommands(CommandRegistry& registry) {
    registry.add("find", "query a collection; returns the first batch and a cursor id", runFindCommand);
    registry.add("getMore", "the next batch of a cursor", runGetMoreCommand);
    registry.add("killCursors", "close cursors", runKillCursorsCommand);
    registry.add("explain", "the query plan of a find or aggregate", runExplainCommand);
}

} // namespace mongo
