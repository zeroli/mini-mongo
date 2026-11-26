#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "mongo/base/status.h"
#include "mongo/db/operation_context.h"
#include "mongo/db/storage/record_store.h"
#include "mongo/db/storage/recovery_unit.h"
#include "mongo/db/storage/sorted_data_interface.h"

namespace mongo {

// The narrow interface between MongoDB and a key-value storage engine such as WiredTiger.
// The engine only knows "idents" (table names); mapping collections to idents is the job of the
// catalog (Step 6).
class KVEngine {
public:
    virtual ~KVEngine() = default;

    // "ephemeral" or "durable", as mongod reports it.
    virtual const char* name() const = 0;

    // Whether committed writes survive a restart.
    virtual bool isDurable() const {
        return false;
    }

    // Forces committed writes to stable storage (fsync of the journal).
    virtual void flushJournal() {}

    // Writes every table to disk so that recovery does not need the journal written so far. The
    // caller must keep writers out, e.g. with a global S lock.
    virtual void checkpoint() {}

    virtual std::unique_ptr<RecoveryUnit> newRecoveryUnit() = 0;

    // Whether concurrent writers to one table are safe (WiredTiger: yes, with document-level
    // concurrency control). If not, collection locks are taken in S/X instead of IS/IX, as MongoDB
    // did for MMAPv1.
    virtual bool supportsDocLocking() const = 0;

    // Creates an empty table. Rolled back if the unit of work aborts.
    virtual Status createRecordStore(OperationContext* opCtx, std::string_view ident) = 0;

    // nullptr if the ident does not exist.
    virtual RecordStore* getRecordStore(std::string_view ident) = 0;

    // Creates an empty index table. Rolled back if the unit of work aborts.
    virtual Status createSortedDataInterface(OperationContext* opCtx,
                                             std::string_view ident,
                                             Ordering ordering,
                                             bool unique) = 0;

    // nullptr if the ident does not exist or is not an index.
    virtual SortedDataInterface* getSortedDataInterface(std::string_view ident) = 0;

    // Drops a record store or index table when the unit of work commits; until then it stays readable, so an abort
    // has nothing to undo.
    virtual Status dropIdent(OperationContext* opCtx, std::string_view ident) = 0;

    virtual std::vector<std::string> getAllIdents() const = 0;
};

} // namespace mongo
