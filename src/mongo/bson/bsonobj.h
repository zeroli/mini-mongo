#pragma once

#include <iosfwd>
#include <string>
#include <string_view>

#include "mongo/base/data_view.h"
#include "mongo/bson/bsonelement.h"
#include "mongo/util/shared_buffer.h"

namespace mongo {

// Documents stored by users may not exceed 16MB.
inline constexpr int kBSONObjMaxUserSize = 16 * 1024 * 1024;

// Internal documents (e.g. an oplog entry wrapping a 16MB user document) get 16KB of headroom.
inline constexpr int kBSONObjMaxInternalSize = kBSONObjMaxUserSize + 16 * 1024;

class BSONObjStlIterator;

// A BSON document: a pointer to its bytes, plus optional shared ownership of the buffer.
//
// Layout (bsonspec.org):
//   document ::= int32 totalSize  element*  0x00
//   element  ::= typeByte  cstring fieldName  value
class BSONObj {
public:
    // The smallest valid document `{}`: 4 bytes of size plus the EOO byte.
    static constexpr int kMinBSONLength = 5;

    // The empty document `{}`, backed by static storage.
    BSONObj();

    // An unowned view: the caller must keep `data` alive while this object is used.
    // Throws BSONObjectTooLarge if the size prefix is outside [5, kBSONObjMaxInternalSize].
    explicit BSONObj(const char* data);

    // Takes shared ownership of a buffer whose first bytes hold a document.
    explicit BSONObj(SharedBuffer buffer);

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

    // Compares element by element; a document that is a prefix of the other sorts first.
    // `ordering` is a pattern like {a: 1, b: -1}: a negative value reverses the comparison of the
    // element at the same position. Field names are compared unless `considerFieldName` is false.
    int woCompare(const BSONObj& other,
                  const BSONObj& ordering = BSONObj(),
                  bool considerFieldName = true) const;

    // The embedded object or array under `name`, or {} if absent or not an object/array.
    BSONObj getObjectField(std::string_view name) const;

    // Linear scan for a top-level field; returns an EOO element if absent.
    BSONElement getField(std::string_view name) const;
    BSONElement operator[](std::string_view name) const {
        return getField(name);
    }
    bool hasField(std::string_view name) const {
        return !getField(name).eoo();
    }

    // EOO for an empty document.
    BSONElement firstElement() const;

    // Number of top-level fields; O(n).
    int nFields() const;

    BSONObjStlIterator begin() const;
    BSONObjStlIterator end() const;

    // Shell-like rendering, e.g. `{ name: "Alice", tags: [ "a", "b" ] }`.
    std::string toString() const;
    void toString(std::string& out, bool isArray, int depth) const;

    // Extended JSON, e.g. `{"_id": {"$oid": "..."}, "n": 1}`. Parse it back with fromjson().
    std::string jsonString(JsonStringFormat format = JsonStringFormat::ExtendedRelaxedV2_0_0,
                           bool isArray = false) const;
    void jsonString(std::string& out, JsonStringFormat format, bool isArray) const;

    // Space-separated lowercase hex bytes, e.g. "05 00 00 00 00". Handy for learning and tests.
    std::string hexDump() const;

private:
    const char* objdata_;
    SharedBuffer ownedBuffer_;
};

std::ostream& operator<<(std::ostream& stream, const BSONObj& obj);

// Orders documents with woCompare(); usable as a std::map / std::set comparator.
struct BSONObjCmp {
    bool operator()(const BSONObj& left, const BSONObj& right) const {
        return left.woCompare(right) < 0;
    }
};

// A BSONObj whose field names are "0", "1", "2", ... Appending it to a builder produces an
// Array element instead of an Object element.
class BSONArray : public BSONObj {
public:
    BSONArray() = default;
    explicit BSONArray(const BSONObj& obj) : BSONObj(obj) {}
};

// Java-style iteration over the elements of a document:
//     BSONObjIterator it(obj);
//     while (it.more()) { BSONElement e = it.next(); ... }
class BSONObjIterator {
public:
    explicit BSONObjIterator(const BSONObj& obj)
        : position_(obj.objdata() + 4), end_(obj.objdata() + obj.objsize() - 1) {}

    bool more() const {
        return position_ < end_;
    }

    BSONElement next() {
        BSONElement element(position_);
        position_ += element.size();
        return element;
    }

private:
    const char* position_;
    const char* end_;  // The trailing EOO byte.
};

// STL-style iterator so that `for (BSONElement e : obj)` works.
class BSONObjStlIterator {
public:
    explicit BSONObjStlIterator(const char* position) : position_(position) {}

    BSONElement operator*() const {
        return BSONElement(position_);
    }

    BSONObjStlIterator& operator++() {
        position_ += BSONElement(position_).size();
        return *this;
    }

    friend bool operator==(const BSONObjStlIterator& left, const BSONObjStlIterator& right) {
        return left.position_ == right.position_;
    }
    friend bool operator!=(const BSONObjStlIterator& left, const BSONObjStlIterator& right) {
        return !(left == right);
    }

private:
    const char* position_;
};

inline BSONObjStlIterator BSONObj::begin() const {
    return BSONObjStlIterator(objdata_ + 4);
}

inline BSONObjStlIterator BSONObj::end() const {
    return BSONObjStlIterator(objdata_ + objsize() - 1);
}

} // namespace mongo
