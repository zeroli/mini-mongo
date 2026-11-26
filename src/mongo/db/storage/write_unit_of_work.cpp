#include "mongo/db/storage/write_unit_of_work.h"

#include "mongo/util/assert_util.h"

namespace mongo {

WriteUnitOfWork::WriteUnitOfWork(OperationContext* opCtx)
    : opCtx_(opCtx), toplevel_(!opCtx->recoveryUnit()->inUnitOfWork()) {
    if (toplevel_) {
        opCtx_->recoveryUnit()->beginUnitOfWork();
    }
}

WriteUnitOfWork::~WriteUnitOfWork() {
    if (toplevel_ && !committed_) {
        opCtx_->recoveryUnit()->abortUnitOfWork();
    }
}

void WriteUnitOfWork::commit() {
    invariant(!committed_);
    if (toplevel_) {
        opCtx_->recoveryUnit()->commitUnitOfWork();
    }
    committed_ = true;
}

} // namespace mongo
