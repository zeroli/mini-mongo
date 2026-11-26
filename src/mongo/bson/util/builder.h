#pragma once

#include <cstddef>
#include <string_view>

#include "mongo/util/shared_buffer.h"

namespace mongo {

// Upper bound for any single buffer, same as MongoDB. Documents themselves are limited to 16MB,
// but internal buffers (e.g. command replies) may be larger.
inline constexpr std::size_t kBufferMaxSize = 64 * 1024 * 1024;

// An append-only, growable byte buffer that writes numbers in little-endian.
// It is the low-level writer underneath BSONObjBuilder and, later, the wire protocol.
class BufBuilder {
public:
    explicit BufBuilder(std::size_t initialSize = 512);

    BufBuilder(const BufBuilder&) = delete;
    BufBuilder& operator=(const BufBuilder&) = delete;

    void appendNum(char value);
    void appendNum(int value);
    void appendNum(long long value);
    void appendNum(double value);
    // Deleted so that a bool never silently becomes a 1-byte or 4-byte integer.
    void appendNum(bool value) = delete;

    void appendBuf(const void* data, std::size_t length);

    // Appends the bytes of `str`, followed by a NUL terminator unless told otherwise.
    void appendStr(std::string_view str, bool includeEndingNull = true);

    // Advances by `bytes` and returns a pointer to the skipped region, e.g. to patch in a length
    // later. The pointer is invalidated by the next append that grows the buffer.
    char* skip(std::size_t bytes) {
        return grow(bytes);
    }

    // Guarantees that `bytes` more bytes can later be appended without reallocating (and thus
    // without failing). BSONObjBuilder reserves the trailing EOO byte this way.
    void reserveBytes(std::size_t bytes);

    // Releases previously reserved bytes so that they can be appended.
    void claimReservedBytes(std::size_t bytes);

    char* buf() {
        return buffer_.get();
    }
    const char* buf() const {
        return buffer_.get();
    }

    int len() const {
        return static_cast<int>(size_);
    }

    // Hands the underlying buffer to the caller and leaves this builder empty.
    SharedBuffer release();

private:
    // Makes room for `bytes` more bytes and returns a pointer to the start of the new region.
    char* grow(std::size_t bytes);
    void growReallocate(std::size_t minSize);

    SharedBuffer buffer_;
    std::size_t size_ = 0;
    std::size_t reservedBytes_ = 0;
};

} // namespace mongo
