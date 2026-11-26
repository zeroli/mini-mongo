#include "mongo/bson/util/builder.h"

#include <algorithm>
#include <cstring>
#include <string>

#include "mongo/base/data_view.h"
#include "mongo/util/assert_util.h"

namespace mongo {

BufBuilder::BufBuilder(std::size_t initialSize) {
    if (initialSize > 0) {
        buffer_ = SharedBuffer::allocate(initialSize);
    }
}

void BufBuilder::appendNum(char value) {
    DataView(grow(sizeof(value))).write(value);
}

void BufBuilder::appendNum(int value) {
    DataView(grow(sizeof(value))).write(value);
}

void BufBuilder::appendNum(long long value) {
    DataView(grow(sizeof(value))).write(value);
}

void BufBuilder::appendNum(double value) {
    DataView(grow(sizeof(value))).write(value);
}

void BufBuilder::appendBuf(const void* data, std::size_t length) {
    if (length > 0) {
        std::memcpy(grow(length), data, length);
    }
}

void BufBuilder::appendStr(std::string_view str, bool includeEndingNull) {
    const std::size_t length = str.size() + (includeEndingNull ? 1 : 0);
    char* destination = grow(length);
    std::memcpy(destination, str.data(), str.size());
    if (includeEndingNull) {
        destination[str.size()] = '\0';
    }
}

void BufBuilder::reserveBytes(std::size_t bytes) {
    const std::size_t minSize = size_ + reservedBytes_ + bytes;
    if (minSize > buffer_.capacity()) {
        growReallocate(minSize);
    }
    reservedBytes_ += bytes;
}

void BufBuilder::claimReservedBytes(std::size_t bytes) {
    invariant(reservedBytes_ >= bytes);
    reservedBytes_ -= bytes;
}

SharedBuffer BufBuilder::release() {
    SharedBuffer released = std::move(buffer_);
    buffer_ = SharedBuffer();
    size_ = 0;
    reservedBytes_ = 0;
    return released;
}

char* BufBuilder::grow(std::size_t bytes) {
    const std::size_t oldSize = size_;
    const std::size_t minSize = size_ + bytes + reservedBytes_;
    if (minSize > buffer_.capacity()) {
        growReallocate(minSize);
    }
    size_ += bytes;
    return buffer_.get() + oldSize;
}

void BufBuilder::growReallocate(std::size_t minSize) {
    if (minSize > kBufferMaxSize) {
        msgasserted(13548,
                    "BufBuilder attempted to grow() to " + std::to_string(minSize) +
                        " bytes, past the 64MB limit.");
    }
    // Doubling keeps the amortized cost of appends constant.
    std::size_t newCapacity = std::max<std::size_t>(buffer_.capacity(), 64);
    while (newCapacity < minSize) {
        newCapacity *= 2;
    }
    buffer_.realloc(std::min(newCapacity, kBufferMaxSize));
}

} // namespace mongo
