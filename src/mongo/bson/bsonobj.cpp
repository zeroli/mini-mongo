#include "mongo/bson/bsonobj.h"

#include <cstring>

namespace mongo {

namespace {
const char kEmptyObject[BSONObj::kMinBSONLength] = {5, 0, 0, 0, 0};
} // namespace

BSONObj::BSONObj() : objdata_(kEmptyObject) {}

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

} // namespace mongo
