#include "mongo/util/shared_buffer.h"

#include <algorithm>
#include <cstring>

#include "mongo/util/assert_util.h"

namespace mongo {

SharedBuffer SharedBuffer::allocate(std::size_t bytes) {
    SharedBuffer buffer;
    buffer.data_ = std::shared_ptr<char[]>(new char[bytes]);
    buffer.capacity_ = bytes;
    return buffer;
}

void SharedBuffer::realloc(std::size_t bytes) {
    invariant(!isShared());
    SharedBuffer resized = allocate(bytes);
    if (data_) {
        std::memcpy(resized.get(), data_.get(), std::min(capacity_, bytes));
    }
    *this = std::move(resized);
}

} // namespace mongo
