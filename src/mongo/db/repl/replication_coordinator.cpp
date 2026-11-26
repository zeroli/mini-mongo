#include "mongo/db/repl/replication_coordinator.h"

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/service_context.h"
#include "mongo/util/assert_util.h"

namespace mongo {
namespace repl {

ReplicationCoordinator* ReplicationCoordinator::get(OperationContext* opCtx) {
    ServiceContext* service = opCtx->getServiceContext();
    return service ? service->getReplicationCoordinator() : nullptr;
}

void ReplicationCoordinator::startReplication(OperationContext* opCtx,
                                              std::string setName,
                                              MemberState state,
                                              std::string syncSource) {
    invariant(state != MemberState::kStandalone);
    invariant(!isReplSet());
    setName_ = std::move(setName);
    syncSource_ = std::move(syncSource);
    oplog_.initialize(opCtx);
    state_ = state;
}

bool ReplicationCoordinator::isOplogEnabledFor(OperationContext* opCtx, const NamespaceString& nss) const {
    return state_ == MemberState::kPrimary && opCtx->writesAreReplicated() && nss.db() != "local";
}

void ReplicationCoordinator::checkCanAcceptWritesFor(const NamespaceString& nss) const {
    uassert(ErrorCodes::InvalidNamespace, "cannot write to '" + nss.ns() + "'", nss != oplogNss());
    uassert(ErrorCodes::NotWritablePrimary, "not primary", state_ != MemberState::kSecondary || nss.db() == "local");
}

void ReplicationCoordinator::appendHelloFields(BSONObjBuilder& builder) const {
    builder.append("isWritablePrimary", state_ != MemberState::kSecondary);
    if (isReplSet()) {
        builder.append("secondary", state_ == MemberState::kSecondary);
        builder.append("setName", setName_);
    }
}

void ReplicationCoordinator::appendStatus(BSONObjBuilder& builder) const {
    uassert(ErrorCodes::NoReplicationEnabled, "not running with --replSet", isReplSet());
    builder.append("set", setName_);
    // MongoDB's member state numbers.
    builder.append("myState", state_ == MemberState::kPrimary ? 1 : 2);
    builder.append("stateStr", state_ == MemberState::kPrimary ? "PRIMARY" : "SECONDARY");
    if (state_ == MemberState::kSecondary) {
        builder.append("syncSourceHost", syncSource_);
    }
    BSONObjBuilder optimes(builder.subobjStart("optimes"));
    optimes.append("appliedOpTime", oplog_.lastTimestamp());
    optimes.done();
}

} // namespace repl
} // namespace mongo
