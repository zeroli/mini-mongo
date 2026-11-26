#pragma once

#include <string>

#include "mongo/base/data_view.h"
#include "mongo/util/shared_buffer.h"

namespace mongo {

// A BSON document: a pointer to its bytes, plus optional shared ownership of the buffer.
//
// Layout (bsonspec.org):
//   document ::= int32 totalSize  element*  0x00
//   element  ::= typeByte  cstring fieldName  value
//
// Step 1 only exposes the raw bytes; Step 2 adds element access and iteration.
class BSONObj {
public:
    // The smallest valid document `{}`: 4 bytes of size plus the EOO byte.
    static constexpr int kMinBSONLength = 5;

    // The empty document `{}`, backed by static storage.
    BSONObj();

    // An unowned view: the caller must keep `data` alive while this object is used.
    explicit BSONObj(const char* data) : objdata_(data) {}

    // Takes shared ownership of a buffer whose first bytes hold a document.
    explicit BSONObj(SharedBuffer buffer) : objdata_(buffer.get()), ownedBuffer_(std::move(buffer)) {}

    const char* objdata() const {
        return objdata_;
    }

    int objsize() const {
        return ConstDataView(objdata_).read<int>();
    }

    bool isEmpty() const {
        return objsize() <= kMinBSONLength;
    }

    bool isOwned() const {
        return ownedBuffer_.get() != nullptr;
    }

    // Returns *this if already owned, otherwise a copy that owns its bytes.
    BSONObj getOwned() const;

    bool binaryEqual(const BSONObj& other) const;

    // Space-separated lowercase hex bytes, e.g. "05 00 00 00 00". Handy for learning and tests.
    std::string hexDump() const;

private:
    const char* objdata_;
    SharedBuffer ownedBuffer_;
};

// A BSONObj whose field names are "0", "1", "2", ... Appending it to a builder produces an
// Array element instead of an Object element.
class BSONArray : public BSONObj {
public:
    BSONArray() = default;
    explicit BSONArray(const BSONObj& obj) : BSONObj(obj) {}
};

} // namespace mongo
