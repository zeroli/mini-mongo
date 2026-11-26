#include "mongo/bson/bsonobj.h"

#include <cstring>
#include <ostream>

#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

const char kEmptyObject[BSONObj::kMinBSONLength] = {5, 0, 0, 0, 0};

void assertValidSize(const char* data) {
    const int size = ConstDataView(data).read<int>();
    if (size < BSONObj::kMinBSONLength || size > kBSONObjMaxInternalSize) {
        uasserted(ErrorCodes::BSONObjectTooLarge,
                  "BSONObj size: " + std::to_string(size) +
                      " is invalid. Size must be between 0 and " +
                      std::to_string(kBSONObjMaxInternalSize) + "(16MB)");
    }
}

} // namespace

BSONObj::BSONObj() : objdata_(kEmptyObject) {}

BSONObj::BSONObj(const char* data) : objdata_(data) {
    assertValidSize(objdata_);
}

BSONObj::BSONObj(SharedBuffer buffer) : objdata_(buffer.get()), ownedBuffer_(std::move(buffer)) {
    assertValidSize(objdata_);
}

BSONObj BSONObj::getOwned() const {
    if (isOwned()) {
        return *this;
    }
    SharedBuffer buffer = SharedBuffer::allocate(objsize());
    std::memcpy(buffer.get(), objdata_, objsize());
    return BSONObj(std::move(buffer));
}

bool BSONObj::binaryEqual(const BSONObj& other) const {
    return objsize() == other.objsize() && std::memcmp(objdata_, other.objdata_, objsize()) == 0;
}

int BSONObj::woCompare(const BSONObj& other, const BSONObj& ordering, bool considerFieldName) const {
    if (objdata_ == other.objdata_) {
        return 0;
    }
    BSONObjIterator left(*this);
    BSONObjIterator right(other);
    BSONObjIterator order(ordering);
    while (true) {
        if (!left.more()) {
            return right.more() ? -1 : 0;
        }
        if (!right.more()) {
            return 1;
        }
        const BSONElement orderElement = order.more() ? order.next() : BSONElement();
        int result = left.next().woCompare(right.next(), considerFieldName);
        if (orderElement.numberDouble() < 0) {
            result = -result;
        }
        if (result != 0) {
            return result;
        }
    }
}

BSONObj BSONObj::getObjectField(std::string_view name) const {
    const BSONElement element = getField(name);
    return element.isABSONObj() ? element.embeddedObject() : BSONObj();
}

BSONElement BSONObj::getField(std::string_view name) const {
    for (BSONElement element : *this) {
        if (element.fieldNameStringData() == name) {
            return element;
        }
    }
    return BSONElement();
}

BSONElement BSONObj::firstElement() const {
    return BSONElement(objdata_ + 4);
}

int BSONObj::nFields() const {
    int count = 0;
    for (auto it = begin(); it != end(); ++it) {
        ++count;
    }
    return count;
}

std::string BSONObj::toString() const {
    std::string out;
    toString(out, false, 0);
    return out;
}

void BSONObj::toString(std::string& out, bool isArray, int depth) const {
    if (isEmpty()) {
        out += isArray ? "[]" : "{}";
        return;
    }
    out += isArray ? "[ " : "{ ";
    bool first = true;
    for (BSONElement element : *this) {
        if (!first) {
            out += ", ";
        }
        first = false;
        element.toString(out, !isArray, depth);
    }
    out += isArray ? " ]" : " }";
}

std::string BSONObj::hexDump() const {
    static const char kHexDigits[] = "0123456789abcdef";
    std::string result;
    for (int i = 0; i < objsize(); ++i) {
        const auto byte = static_cast<unsigned char>(objdata_[i]);
        if (i > 0) {
            result += ' ';
        }
        result += kHexDigits[byte >> 4];
        result += kHexDigits[byte & 0xF];
    }
    return result;
}

std::ostream& operator<<(std::ostream& stream, const BSONObj& obj) {
    return stream << obj.toString();
}

} // namespace mongo
