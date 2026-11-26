#pragma once

#include <atomic>
#include <mutex>

#include "mongo/base/status.h"
#include "mongo/bson/bsonobj.h"
#include "mongo/bson/timestamp.h"
#include "mongo/db/namespace_string.h"
#include "mongo/db/operation_context.h"

namespace mongo {

class Collection;

namespace repl {

// local.oplog.rs. The "local" database is never replicated: each member has its own oplog.
const NamespaceString& oplogNss();

// The oplog of this server: a collection of entries such as
//
//     {_id: Timestamp(1700000000, 3), ts: Timestamp(1700000000, 3), op: "i", ns: "test.users",
//      o: {_id: 1, name: "Alice"}, wall: Date(...)}
//
// ordered by their timestamp. MongoDB's oplog has no _id; WiredTiger uses ts as the RecordId so
// that a reader can seek to "after ts". Here _id = ts gives the same seek through the _id index.
//
// Writers append to the oplog without taking its collection lock (the tables are internally
// synchronized). To keep timestamps in commit order, a writer holds the oplog slot from its first
// entry until its unit of work commits or aborts. Readers stop at the visibility timestamp, the
// newest entry known to be committed, so they never see an entry that might still roll back.
class LocalOplog {
public:
    // Creates local.oplog.rs if needed and continues the clock after its last entry.
    void initialize(OperationContext* opCtx);

    bool isInitialized() const {
        return collection_ != nullptr;
    }

    // Assigns the next timestamp to `entry` (without _id/ts) and inserts it in the caller's unit
    // of work. Returns the timestamp.
    Timestamp append(OperationContext* opCtx, const BSONObj& entry);

    // Inserts an entry fetched from the sync source as it is, in the caller's unit of work.
    void insertFetched(OperationContext* opCtx, const BSONObj& entry);

    // The newest timestamp in the oplog: on a secondary, how far it has applied.
    Timestamp lastTimestamp() const {
        return Timestamp::fromULL(last_.load());
    }

    // Readers must not return entries after this one; they may still roll back.
    Timestamp visibleTimestamp() const {
        return Timestamp::fromULL(visible_.load());
    }

private:
    void acquireSlot(OperationContext* opCtx);
    void insert(OperationContext* opCtx, const BSONObj& doc, Timestamp ts);

    std::mutex slotMutex_;
    // The operation holding the slot; only that thread compares equal to its own opCtx.
    std::atomic<const OperationContext*> slotOwner_{nullptr};
    Collection* collection_ = nullptr;
    std::atomic<unsigned long long> last_{0};
    std::atomic<unsigned long long> visible_{0};
};

// Hooks called by every replicated write, in its unit of work (MongoDB's OpObserver). Each one
// appends an oplog entry unless replication is off, the namespace is in "local", or the operation
// is itself applying oplog entries.
class OpObserver {
public:
    static void onInsert(OperationContext* opCtx, const NamespaceString& nss, const BSONObj& doc);
    // Logs the whole new document, which makes applying the entry idempotent. MongoDB logs a
    // $set/$unset diff instead, which is smaller but needs more care.
    static void onUpdate(OperationContext* opCtx, const NamespaceString& nss, const BSONObj& newDoc);
    static void onDelete(OperationContext* opCtx, const NamespaceString& nss, const BSONElement& id);
    static void onCreateCollection(OperationContext* opCtx, const NamespaceString& nss);
    static void onDropCollection(OperationContext* opCtx, const NamespaceString& nss);
    static void onCreateIndex(OperationContext* opCtx, const NamespaceString& nss, const BSONObj& spec);
    static void onDropIndex(OperationContext* opCtx, const NamespaceString& nss, const std::string& name);
};

// Applies one oplog entry on a secondary and records it in the local oplog. Idempotent: applying
// an entry again, or a sequence of entries again from any earlier point, gives the same data.
// That is what makes a crash between applying and recording harmless.
Status applyOplogEntry(OperationContext* opCtx, const BSONObj& entry);

// Turns off oplog entries for the writes of the scope.
class UnreplicatedWritesBlock {
public:
    explicit UnreplicatedWritesBlock(OperationContext* opCtx)
        : opCtx_(opCtx), previous_(opCtx->writesAreReplicated()) {
        opCtx_->setReplicatedWrites(false);
    }
    ~UnreplicatedWritesBlock() {
        opCtx_->setReplicatedWrites(previous_);
    }

    UnreplicatedWritesBlock(const UnreplicatedWritesBlock&) = delete;
    UnreplicatedWritesBlock& operator=(const UnreplicatedWritesBlock&) = delete;

private:
    OperationContext* opCtx_;
    bool previous_;
};

} // namespace repl
} // namespace mongo
