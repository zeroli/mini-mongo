#include "mongo/db/storage/recovery_unit.h"

#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

class CallbackChange : public RecoveryUnit::Change {
public:
    CallbackChange(std::function<void()> onCommit, std::function<void()> onRollback)
        : onCommit_(std::move(onCommit)), onRollback_(std::move(onRollback)) {}

    void commit() override {
        if (onCommit_) {
            onCommit_();
        }
    }

    void rollback() override {
        if (onRollback_) {
            onRollback_();
        }
    }

private:
    std::function<void()> onCommit_;
    std::function<void()> onRollback_;
};

} // namespace

RecoveryUnit::~RecoveryUnit() {
    if (inUnitOfWork_) {
        abortUnitOfWork();
    }
}

void RecoveryUnit::beginUnitOfWork() {
    invariant(!inUnitOfWork_);
    inUnitOfWork_ = true;
}

void RecoveryUnit::commitUnitOfWork() {
    invariant(inUnitOfWork_);
    doCommitUnitOfWork();
    // Detach first so that handlers see a clean state.
    auto changes = std::move(changes_);
    changes_.clear();
    inUnitOfWork_ = false;
    for (auto& change : changes) {
        change->commit();
    }
}

void RecoveryUnit::abortUnitOfWork() {
    invariant(inUnitOfWork_);
    doAbortUnitOfWork();
    auto changes = std::move(changes_);
    changes_.clear();
    inUnitOfWork_ = false;
    // Undo the newest change first, so each rollback sees the state its change produced.
    for (auto it = changes.rbegin(); it != changes.rend(); ++it) {
        (*it)->rollback();
    }
}

void RecoveryUnit::registerChange(std::unique_ptr<Change> change) {
    invariant(inUnitOfWork_);
    changes_.push_back(std::move(change));
}

void RecoveryUnit::onCommit(std::function<void()> callback) {
    registerChange(std::make_unique<CallbackChange>(std::move(callback), nullptr));
}

void RecoveryUnit::onRollback(std::function<void()> callback) {
    registerChange(std::make_unique<CallbackChange>(nullptr, std::move(callback)));
}

} // namespace mongo
