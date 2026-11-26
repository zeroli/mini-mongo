#pragma once

#include <cstddef>
#include <deque>
#include <limits>
#include <vector>

#include "mongo/bson/bsonobj.h"
#include "mongo/db/record_id.h"

namespace mongo {

using WorkingSetID = std::size_t;
inline constexpr WorkingSetID kInvalidWorkingSetId = std::numeric_limits<WorkingSetID>::max();

// One result flowing between stages: a document, and the RecordId it came from if any.
// Step 10 adds a third form, an index key without the document.
struct WorkingSetMember {
    enum State {
        INVALID,
        RID_AND_OBJ,  // A document read from the collection.
        OWNED_OBJ,    // A computed document, e.g. after projection; no RecordId.
    };

    State state = INVALID;
    RecordId recordId;
    BSONObj doc;

    bool hasRecordId() const {
        return state == RID_AND_OBJ;
    }

    void clear() {
        state = INVALID;
        recordId = RecordId();
        doc = BSONObj();
    }
};

// The pool of in-flight results of one query plan. Stages pass WorkingSetIDs instead of
// documents, so a result is built once and handed along by id. Pointers returned by get() stay
// valid until the member is freed.
class WorkingSet {
public:
    WorkingSetID allocate();

    WorkingSetMember* get(WorkingSetID id);

    void free(WorkingSetID id);

    // Members currently allocated.
    std::size_t size() const {
        return members_.size() - freeList_.size();
    }

private:
    // A deque so that allocating never moves existing members.
    std::deque<WorkingSetMember> members_;
    std::vector<WorkingSetID> freeList_;
};

} // namespace mongo
