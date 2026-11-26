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

// The index key a result came from, e.g. {keyPattern: {a: 1}, keyData: {"": 5}}.
struct IndexKeyDatum {
    BSONObj keyPattern;
    BSONObj keyData;
};

// One result flowing between stages: a document, or an index key, and the RecordId it came from.
struct WorkingSetMember {
    enum State {
        INVALID,
        RID_AND_IDX,  // An index entry; FETCH turns it into RID_AND_OBJ.
        RID_AND_OBJ,  // A document read from the collection.
        OWNED_OBJ,    // A computed document, e.g. after projection; no RecordId.
    };

    State state = INVALID;
    RecordId recordId;
    BSONObj doc;
    std::vector<IndexKeyDatum> keyData;

    bool hasRecordId() const {
        return state == RID_AND_OBJ || state == RID_AND_IDX;
    }

    void clear() {
        state = INVALID;
        recordId = RecordId();
        doc = BSONObj();
        keyData.clear();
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
