#pragma once

#include <string>

#include "mongo/db/namespace_string.h"
#include "mongo/db/operation_context.h"
#include "mongo/db/repl/oplog.h"

namespace mongo {

class BSONObjBuilder;

namespace repl {

// This server's role in replication (MongoDB's ReplicationCoordinator, without elections): a
// standalone server keeps no oplog; with --replSet it is either the primary, which accepts writes
// and logs them, or a secondary, which only applies what it fetches from its sync source.
class ReplicationCoordinator {
public:
    enum class MemberState {
        kStandalone,
        kPrimary,
        kSecondary,
    };

    // nullptr without a ServiceContext.
    static ReplicationCoordinator* get(OperationContext* opCtx);

    // Joins replica set `setName` as primary or secondary and opens the oplog. `syncSource`
    // ("host:port") is where a secondary fetches from. Called once at startup.
    void startReplication(OperationContext* opCtx, std::string setName, MemberState state, std::string syncSource);

    MemberState getMemberState() const {
        return state_;
    }

    bool isReplSet() const {
        return state_ != MemberState::kStandalone;
    }

    LocalOplog* getOplog() {
        return &oplog_;
    }

    // Whether writes to `nss` should produce oplog entries.
    bool isOplogEnabledFor(OperationContext* opCtx, const NamespaceString& nss) const;

    // Throws NotWritablePrimary on a secondary (except for "local") and refuses writes to the
    // oplog itself, which only replication may change.
    void checkCanAcceptWritesFor(const NamespaceString& nss) const;

    // setName, isWritablePrimary and secondary for hello.
    void appendHelloFields(BSONObjBuilder& builder) const;

    // The replSetGetStatus reply; NoReplicationEnabled on a standalone server.
    void appendStatus(BSONObjBuilder& builder) const;

private:
    MemberState state_ = MemberState::kStandalone;
    std::string setName_;
    std::string syncSource_;
    LocalOplog oplog_;
};

} // namespace repl
} // namespace mongo
