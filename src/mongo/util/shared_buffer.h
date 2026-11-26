#pragma once

#include <cstddef>
#include <memory>

namespace mongo {

// A reference-counted heap buffer. Builders write into it, then hand it to BSONObj so the
// finished document can be shared without copying.
class SharedBuffer {
public:
    SharedBuffer() = default;

    static SharedBuffer allocate(std::size_t bytes);

    // Resizes the buffer and keeps the common prefix. The buffer must not be shared.
    void realloc(std::size_t bytes);

    char* get() const {
        return data_.get();
    }

    std::size_t capacity() const {
        return capacity_;
    }

    bool isShared() const {
        return data_.use_count() > 1;
    }

private:
    std::shared_ptr<char[]> data_;
    std::size_t capacity_ = 0;
};

} // namespace mongo
