#pragma once

#include <cstring>

#include "mongo/bson/bsonobj.h"
#include "mongo/db/record_id.h"
#include "mongo/util/shared_buffer.h"

namespace mongo {

// The bytes of one record. Either a view (valid only as long as the storage engine says so) or
// shared ownership of an immutable buffer.
class RecordData {
public:
    RecordData() = default;

    RecordData(const char* data, int size) : data_(data), size_(size) {}

    RecordData(SharedBuffer buffer, int size)
        : data_(buffer.get()), size_(size), ownedBuffer_(std::move(buffer)) {}

    const char* data() const {
        return data_;
    }

    int size() const {
        return size_;
    }

    bool isOwned() const {
        return ownedBuffer_.get() != nullptr;
    }

    RecordData getOwned() const {
        if (isOwned()) {
            return *this;
        }
        SharedBuffer buffer = SharedBuffer::allocate(size_);
        std::memcpy(buffer.get(), data_, size_);
        return RecordData(std::move(buffer), size_);
    }

    // Interprets the bytes as a BSON document, sharing ownership when possible.
    BSONObj toBson() const {
        return isOwned() ? BSONObj(ownedBuffer_) : BSONObj(data_);
    }

private:
    const char* data_ = nullptr;
    int size_ = 0;
    SharedBuffer ownedBuffer_;
};

struct Record {
    RecordId id;
    RecordData data;
};

} // namespace mongo
