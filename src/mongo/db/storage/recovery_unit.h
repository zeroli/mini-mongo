#pragma once

#include <functional>
#include <memory>
#include <vector>

namespace mongo {

// The storage engine's per-operation transaction. Writes happen inside a unit of work, which
// either commits or aborts as a whole.
//
// Storage components register a Change for every modification; on abort the changes roll back
// in reverse order, on commit their commit hooks run in order. The in-memory engine applies
// writes immediately and relies entirely on these rollback handlers; WiredTiger instead keeps
// uncommitted writes in its own transaction and uses Changes only for in-memory side effects
// such as catalog caches.
class RecoveryUnit {
public:
    class Change {
    public:
        virtual ~Change() = default;
        virtual void commit() = 0;
        virtual void rollback() = 0;
    };

    RecoveryUnit() = default;
    RecoveryUnit(const RecoveryUnit&) = delete;
    RecoveryUnit& operator=(const RecoveryUnit&) = delete;

    // Aborts an unfinished unit of work.
    virtual ~RecoveryUnit();

    void beginUnitOfWork();
    void commitUnitOfWork();
    void abortUnitOfWork();

    bool inUnitOfWork() const {
        return inUnitOfWork_;
    }

    // Only valid inside a unit of work. Handlers must not throw.
    void registerChange(std::unique_ptr<Change> change);
    void onCommit(std::function<void()> callback);
    void onRollback(std::function<void()> callback);

protected:
    // Engine hooks: run when the outermost unit of work commits (before the commit handlers) or
    // aborts (before the rollbacks). A journaling engine makes the commit durable here.
    virtual void doCommitUnitOfWork() {}
    virtual void doAbortUnitOfWork() {}

private:
    bool inUnitOfWork_ = false;
    std::vector<std::unique_ptr<Change>> changes_;
};

} // namespace mongo
