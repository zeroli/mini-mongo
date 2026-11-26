#include "mongo/db/repl/oplog.h"

#include <algorithm>

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/catalog/create_collection.h"
#include "mongo/db/catalog/create_indexes.h"
#include "mongo/db/concurrency/d_concurrency.h"
#include "mongo/db/db_raii.h"
#include "mongo/db/ops/write_ops.h"
#include "mongo/db/repl/replication_coordinator.h"
#include "mongo/db/storage/write_unit_of_work.h"
#include "mongo/util/assert_util.h"
#include "mongo/util/time_support.h"

namespace mongo {
namespace repl {

const NamespaceString& oplogNss() {
    static const NamespaceString nss("local.oplog.rs");
    return nss;
}

void LocalOplog::initialize(OperationContext* opCtx) {
    if (Status status = createCollection(opCtx, oplogNss()); status.code() != ErrorCodes::NamespaceExists) {
        uassertStatusOK(status);
    }
    AutoGetCollection autoCollection(opCtx, oplogNss(), MODE_IS);
    collection_ = autoCollection.getCollection();
    // Entries are inserted in timestamp order, so the last record has the newest one.
    auto cursor = collection_->getCursor(opCtx, false);
    if (auto record = cursor->next()) {
        last_.store(record->data.toBson()["ts"].timestamp().asULL());
    }
    visible_.store(last_.load());
}

void LocalOplog::acquireSlot(OperationContext* opCtx) {
    invariant(opCtx->recoveryUnit()->inUnitOfWork());
    if (slotOwner_.load() == opCtx) {
        return;
    }
    slotMutex_.lock();
    slotOwner_.store(opCtx);
    opCtx->recoveryUnit()->onCommit([this] {
        // Everything up to last_ is committed now: no other writer can hold an earlier timestamp.
        visible_.store(last_.load());
        slotOwner_.store(nullptr);
        slotMutex_.unlock();
    });
    opCtx->recoveryUnit()->onRollback([this] {
        slotOwner_.store(nullptr);
        slotMutex_.unlock();
    });
}

void LocalOplog::insert(OperationContext* opCtx, const BSONObj& doc, Timestamp ts) {
    uassertStatusOK(collection_->insertDocument(opCtx, doc).getStatus());
    last_.store(std::max(last_.load(), ts.asULL()));
}

Timestamp LocalOplog::append(OperationContext* opCtx, const BSONObj& entry) {
    acquireSlot(opCtx);
    const Date_t now = Date_t::now();
    const auto seconds = static_cast<std::uint32_t>(now.toMillisSinceEpoch() / 1000);
    const Timestamp previous = lastTimestamp();
    // Strictly increasing even if the clock goes backwards or many writes share a second.
    const Timestamp ts = seconds > previous.getSecs() ? Timestamp(seconds, 1)
                                                     : Timestamp(previous.getSecs(), previous.getInc() + 1);
    BSONObjBuilder doc;
    doc.append("_id", ts);
    doc.append("ts", ts);
    for (const BSONElement& field : entry) {
        doc.append(field);
    }
    doc.append("wall", now);
    insert(opCtx, doc.obj(), ts);
    return ts;
}

void LocalOplog::insertFetched(OperationContext* opCtx, const BSONObj& entry) {
    acquireSlot(opCtx);
    insert(opCtx, entry, entry["ts"].timestamp());
}

namespace {

void log(OperationContext* opCtx, const NamespaceString& nss, const BSONObj& entry) {
    ReplicationCoordinator* coordinator = ReplicationCoordinator::get(opCtx);
    if (coordinator && coordinator->isOplogEnabledFor(opCtx, nss)) {
        coordinator->getOplog()->append(opCtx, entry);
    }
}

void logCommand(OperationContext* opCtx, const NamespaceString& nss, const BSONObj& command) {
    log(opCtx, nss, BSON("op" << "c" << "ns" << std::string(nss.db()) + ".$cmd" << "o" << command));
}

BSONObj idDocument(const BSONElement& id) {
    BSONObjBuilder builder;
    builder.appendAs(id, "_id");
    return builder.obj();
}

} // namespace

void OpObserver::onInsert(OperationContext* opCtx, const NamespaceString& nss, const BSONObj& doc) {
    log(opCtx, nss, BSON("op" << "i" << "ns" << nss.ns() << "o" << doc));
}

void OpObserver::onUpdate(OperationContext* opCtx, const NamespaceString& nss, const BSONObj& newDoc) {
    log(opCtx, nss, BSON("op" << "u" << "ns" << nss.ns() << "o2" << idDocument(newDoc["_id"]) << "o" << newDoc));
}

void OpObserver::onDelete(OperationContext* opCtx, const NamespaceString& nss, const BSONElement& id) {
    log(opCtx, nss, BSON("op" << "d" << "ns" << nss.ns() << "o" << idDocument(id)));
}

void OpObserver::onCreateCollection(OperationContext* opCtx, const NamespaceString& nss) {
    logCommand(opCtx, nss, BSON("create" << nss.coll()));
}

void OpObserver::onDropCollection(OperationContext* opCtx, const NamespaceString& nss) {
    logCommand(opCtx, nss, BSON("drop" << nss.coll()));
}

void OpObserver::onCreateIndex(OperationContext* opCtx, const NamespaceString& nss, const BSONObj& spec) {
    // Creating a collection implies its _id index.
    if (spec["name"].str() != "_id_") {
        logCommand(opCtx, nss, BSON("createIndexes" << nss.coll() << "spec" << spec));
    }
}

void OpObserver::onDropIndex(OperationContext* opCtx, const NamespaceString& nss, const std::string& name) {
    logCommand(opCtx, nss, BSON("dropIndexes" << nss.coll() << "index" << name));
}

namespace {

// Ignores the errors that only mean "already done", which makes DDL entries idempotent.
void ignoreAlreadyDone(const Status& status, ErrorCodes::Error alreadyDone) {
    if (status.code() != alreadyDone) {
        uassertStatusOK(status);
    }
}

void applyCommand(OperationContext* opCtx, std::string_view db, const BSONObj& command) {
    const BSONElement first = command.firstElement();
    const std::string name(first.fieldNameStringData());
    const NamespaceString nss(db, first.valueStringData());
    if (name == "create") {
        ignoreAlreadyDone(createCollection(opCtx, nss), ErrorCodes::NamespaceExists);
    } else if (name == "drop") {
        ignoreAlreadyDone(dropCollection(opCtx, nss), ErrorCodes::NamespaceNotFound);
    } else if (name == "createIndexes") {
        // Skips an index that already exists.
        uassertStatusOK(createIndexes(opCtx, nss, {command["spec"].embeddedObject()}).getStatus());
    } else if (name == "dropIndexes") {
        const Status status = dropIndexes(opCtx, nss, command["index"]).getStatus();
        if (status.code() != ErrorCodes::NamespaceNotFound) {
            ignoreAlreadyDone(status, ErrorCodes::IndexNotFound);
        }
    } else {
        uasserted(ErrorCodes::FailedToParse, "unknown oplog command: " + command.toString());
    }
}

} // namespace

Status applyOplogEntry(OperationContext* opCtx, const BSONObj& entry) {
    try {
        {
            UnreplicatedWritesBlock unreplicated(opCtx);
            const std::string op = entry["op"].str();
            const NamespaceString nss(entry["ns"].str());
            const BSONObj o = entry["o"].embeddedObject();
            if (op == "i" || op == "u") {
                // Both carry the whole document: replace it, or insert it if it is not there.
                UpdateRequest request;
                request.nss = nss;
                request.query = idDocument(o["_id"]);
                request.update = o;
                request.upsert = true;
                uassertStatusOK(performUpdate(opCtx, request).getStatus());
            } else if (op == "d") {
                uassertStatusOK(performDelete(opCtx, DeleteRequest{nss, o, false}).getStatus());
            } else if (op == "c") {
                applyCommand(opCtx, nss.db(), o);
            } else if (op != "n") {
                uasserted(ErrorCodes::FailedToParse, "unknown oplog entry type: " + entry.toString());
            }
        }
        // A crash right here applies the entry again after the restart; idempotency makes that safe.
        LocalOplog* oplog = ReplicationCoordinator::get(opCtx)->getOplog();
        if (!(oplog->lastTimestamp() < entry["ts"].timestamp())) {
            return Status::OK();  // Applied again from an earlier point: already recorded.
        }
        Lock::GlobalLock globalLock(opCtx, MODE_IX);
        WriteUnitOfWork wuow(opCtx);
        oplog->insertFetched(opCtx, entry);
        wuow.commit();
    } catch (const DBException& exception) {
        return exception.toStatus().withContext("applying oplog entry " + entry.toString());
    }
    return Status::OK();
}

} // namespace repl
} // namespace mongo
