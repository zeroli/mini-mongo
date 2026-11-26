#include "mongo/db/ops/write_ops.h"

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/catalog/collection_catalog.h"
#include "mongo/db/dbhelpers.h"
#include "mongo/db/exec/collection_scan.h"
#include "mongo/db/exec/idhack.h"
#include "mongo/db/exec/write_stages.h"
#include "mongo/db/matcher/expression_parser.h"
#include "mongo/db/ops/insert.h"
#include "mongo/db/update/update_driver.h"

namespace mongo {

namespace {

// Drives a write plan to completion; write stages never return documents.
void runToCompletion(PlanStage& root) {
    WorkingSetID id = kInvalidWorkingSetId;
    while (root.work(&id) != PlanStage::IS_EOF) {
    }
}

const MatchExpression* filterOrNull(const MatchExpression& query) {
    return query.matchType() == MatchExpression::AND && query.numChildren() == 0 ? nullptr : &query;
}

// The stage that finds the documents to write: IDHACK for {_id: value}, a scan otherwise.
std::unique_ptr<PlanStage> makeScan(OperationContext* opCtx,
                                    const Collection* collection,
                                    WorkingSet* workingSet,
                                    const BSONObj& rawQuery,
                                    const MatchExpression& query) {
    if (IDHackStage::supportsQuery(rawQuery)) {
        return std::make_unique<IDHackStage>(opCtx, collection, workingSet, rawQuery);
    }
    return std::make_unique<CollectionScan>(opCtx, collection, workingSet, filterOrNull(query));
}

} // namespace

StatusWith<UpdateResult> performUpdate(OperationContext* opCtx, const UpdateRequest& request) {
    if (Status status = userAllowedCreateNS(request.nss); request.upsert && !status.isOK()) {
        return status;
    }
    auto driver = UpdateDriver::parse(request.update);
    if (!driver.isOK()) {
        return driver.getStatus();
    }
    if (driver.getValue()->isReplacement() && request.multi) {
        return Status(ErrorCodes::FailedToParse, "multi update is not supported for replacement-style update");
    }
    auto query = MatchExpressionParser::parse(request.query);
    if (!query.isOK()) {
        return query.getStatus();
    }

    UpdateResult result;
    try {
        Collection* collection = CollectionCatalog::get(opCtx)->lookupCollectionByNamespace(request.nss);
        if (collection) {
            WorkingSet workingSet;
            auto scan = makeScan(opCtx, collection, &workingSet, request.query, *query.getValue());
            UpdateStage update(opCtx, &workingSet, std::move(scan), collection, driver.getValue().get(),
                               query.getValue().get(), request.multi);
            runToCompletion(update);
            result.numMatched = update.numMatched();
            result.numModified = update.numModified();
        }
        if (result.numMatched == 0 && request.upsert) {
            const BSONObj newDoc = uassertStatusOK(driver.getValue()->makeUpsertDocument(*query.getValue()));
            const BSONObj stored = uassertStatusOK(Helpers::insert(opCtx, request.nss, newDoc));
            BSONObjBuilder id;
            id.append(stored["_id"]);
            result.upsertedId = id.obj();
        }
    } catch (const DBException& exception) {
        return exception.toStatus();
    }
    return result;
}

StatusWith<long long> performDelete(OperationContext* opCtx, const DeleteRequest& request) {
    auto query = MatchExpressionParser::parse(request.query);
    if (!query.isOK()) {
        return query.getStatus();
    }
    Collection* collection = CollectionCatalog::get(opCtx)->lookupCollectionByNamespace(request.nss);
    if (!collection) {
        return 0LL;
    }
    try {
        WorkingSet workingSet;
        auto scan = makeScan(opCtx, collection, &workingSet, request.query, *query.getValue());
        DeleteStage remove(opCtx, &workingSet, std::move(scan), collection, request.multi);
        runToCompletion(remove);
        return remove.numDeleted();
    } catch (const DBException& exception) {
        return exception.toStatus();
    }
}

} // namespace mongo
