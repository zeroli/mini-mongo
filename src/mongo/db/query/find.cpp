#include "mongo/db/query/find.h"

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/cursor_manager.h"
#include "mongo/db/db_raii.h"
#include "mongo/db/query/get_executor.h"
#include "mongo/db/repl/replication_coordinator.h"
#include "mongo/db/service_context.h"

namespace mongo {

namespace {

CursorManager* cursorManager(OperationContext* opCtx) {
    return opCtx->getServiceContext()->getCursorManager();
}

// For a read of the oplog: the newest entry the reader may see, taken before reading. Entries after
// it may belong to units of work that are still running.
std::optional<Timestamp> oplogVisibility(OperationContext* opCtx, const NamespaceString& nss) {
    repl::ReplicationCoordinator* coordinator = repl::ReplicationCoordinator::get(opCtx);
    if (nss != repl::oplogNss() || !coordinator->getOplog()->isInitialized()) {
        return std::nullopt;
    }
    return coordinator->getOplog()->visibleTimestamp();
}

// Fills `out` from `executor`; returns true if the executor is exhausted. An oplog entry past
// `visibility` ends the batch and the cursor; the reader asks again later.
bool fillBatch(PlanExecutor& executor,
               std::optional<long long> batchSize,
               std::optional<Timestamp> visibility,
               std::vector<BSONObj>& out) {
    long long bytes = 0;
    while (!batchSize || static_cast<long long>(out.size()) < *batchSize) {
        // Leave room for the reply envelope within the 16MB message limit.
        if (bytes >= kBSONObjMaxUserSize) {
            return false;
        }
        BSONObj doc;
        if (executor.getNext(&doc) == PlanExecutor::IS_EOF) {
            return true;
        }
        if (const BSONElement ts = doc["ts"];
            visibility && ts.type() == bsonTimestamp && *visibility < ts.timestamp()) {
            return true;
        }
        bytes += doc.objsize();
        out.push_back(std::move(doc));
    }
    return executor.isEOF();
}

} // namespace

BSONObj CursorResponse::toBSON(bool isFirstBatch) const {
    BSONObjBuilder builder;
    {
        BSONObjBuilder cursor(builder.subobjStart("cursor"));
        BSONArrayBuilder batchBuilder(cursor.subarrayStart(isFirstBatch ? "firstBatch" : "nextBatch"));
        for (const BSONObj& doc : batch) {
            batchBuilder.append(doc);
        }
        batchBuilder.done();
        cursor.append("id", cursorId);
        cursor.append("ns", nss.ns());
    }
    builder.append("ok", 1.0);
    return builder.obj();
}

StatusWith<CursorResponse> runFind(OperationContext* opCtx, const FindCommandRequest& request) {
    auto query = CanonicalQuery::canonicalize(request);
    if (!query.isOK()) {
        return query.getStatus();
    }
    AutoGetCollection autoCollection(opCtx, request.nss, MODE_IS);
    const Collection* collection = autoCollection.getCollection();
    const std::optional<Timestamp> visibility = oplogVisibility(opCtx, request.nss);
    std::unique_ptr<PlanExecutor> executor;
    try {
        executor = getExecutorFind(opCtx, collection, std::move(query).getValue());
    } catch (const DBException& exception) {
        // Planning failed before anything ran, e.g. a bad hint.
        return exception.toStatus();
    }
    try {
        CursorResponse response;
        response.nss = request.nss;
        const bool exhausted = fillBatch(*executor, request.batchSize ? request.batchSize : kDefaultFirstBatchSize,
                                         visibility, response.batch);
        if (!exhausted && !request.singleBatch) {
            executor->saveState();
            executor->detachFromOperationContext();
            response.cursorId = cursorManager(opCtx)->registerCursor(std::move(executor));
        }
        return response;
    } catch (const DBException& exception) {
        return exception.toStatus().withContext("Executor error during find command");
    }
}

StatusWith<CursorResponse> runGetMore(OperationContext* opCtx,
                                      const NamespaceString& nss,
                                      long long cursorId,
                                      std::optional<long long> batchSize) {
    CursorManager* manager = cursorManager(opCtx);
    std::unique_ptr<ClientCursorPin> pin;
    try {
        pin = manager->pinCursor(cursorId);
    } catch (const DBException& exception) {
        return exception.toStatus();
    }
    ClientCursor* cursor = pin->getCursor();
    if (cursor->nss != nss) {
        return Status(ErrorCodes::Unauthorized,
                      "Requested getMore on namespace '" + nss.ns() + "', but cursor belongs to a different namespace " +
                          cursor->nss.ns());
    }

    CursorResponse response;
    response.nss = nss;
    try {
        // Released before the pin: the cursor is parked again only after its locks are gone.
        AutoGetCollection autoCollection(opCtx, nss, MODE_IS);
        const std::optional<Timestamp> visibility = oplogVisibility(opCtx, nss);
        PlanExecutor& executor = *cursor->executor;
        executor.reattachToOperationContext(opCtx);
        executor.restoreState();
        const bool exhausted = fillBatch(executor, batchSize, visibility, response.batch);
        cursor->numReturned += static_cast<long long>(response.batch.size());
        if (exhausted) {
            pin->deleteUnderlying();
        } else {
            executor.saveState();
            executor.detachFromOperationContext();
            response.cursorId = cursorId;
        }
    } catch (const DBException& exception) {
        // A failed getMore leaves the plan in an unknown state, so the cursor is closed.
        pin->deleteUnderlying();
        return exception.toStatus().withContext("Executor error during getMore");
    }
    return response;
}

bool killCursor(OperationContext* opCtx, long long cursorId) {
    return cursorManager(opCtx)->killCursor(cursorId);
}

} // namespace mongo
