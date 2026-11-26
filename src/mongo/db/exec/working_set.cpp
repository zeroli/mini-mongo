#include "mongo/db/exec/working_set.h"

#include "mongo/util/assert_util.h"

namespace mongo {

WorkingSetID WorkingSet::allocate() {
    if (!freeList_.empty()) {
        const WorkingSetID id = freeList_.back();
        freeList_.pop_back();
        return id;
    }
    members_.emplace_back();
    return members_.size() - 1;
}

WorkingSetMember* WorkingSet::get(WorkingSetID id) {
    invariant(id < members_.size());
    return &members_[id];
}

void WorkingSet::free(WorkingSetID id) {
    invariant(id < members_.size());
    members_[id].clear();
    freeList_.push_back(id);
}

} // namespace mongo
