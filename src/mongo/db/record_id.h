#pragma once

#include <cstddef>
#include <functional>
#include <iosfwd>
#include <limits>
#include <string>

namespace mongo {

// The storage engine's address of a record within one collection, like a row id. Users never
// see it; indexes map keys to RecordIds. MongoDB also supports string RecordIds for clustered
// collections; mini-mongo only has the 64-bit integer form.
class RecordId {
public:
    // The null RecordId, which never addresses a record.
    RecordId() = default;
    explicit RecordId(long long repr) : repr_(repr) {}

    static RecordId minLong() {
        return RecordId(std::numeric_limits<long long>::min());
    }

    static RecordId maxLong() {
        return RecordId(std::numeric_limits<long long>::max());
    }

    bool isNull() const {
        return repr_ == 0;
    }

    // Ids handed out for user records are positive.
    bool isValid() const {
        return repr_ > 0;
    }

    long long getLong() const {
        return repr_;
    }

    std::string toString() const {
        return "RecordId(" + std::to_string(repr_) + ")";
    }

    friend bool operator==(RecordId left, RecordId right) {
        return left.repr_ == right.repr_;
    }
    friend bool operator!=(RecordId left, RecordId right) {
        return left.repr_ != right.repr_;
    }
    friend bool operator<(RecordId left, RecordId right) {
        return left.repr_ < right.repr_;
    }
    friend bool operator<=(RecordId left, RecordId right) {
        return left.repr_ <= right.repr_;
    }
    friend bool operator>(RecordId left, RecordId right) {
        return left.repr_ > right.repr_;
    }
    friend bool operator>=(RecordId left, RecordId right) {
        return left.repr_ >= right.repr_;
    }

    struct Hasher {
        std::size_t operator()(RecordId id) const {
            return std::hash<long long>()(id.repr_);
        }
    };

private:
    long long repr_ = 0;
};

inline std::ostream& operator<<(std::ostream& stream, RecordId id) {
    return stream << id.toString();
}

} // namespace mongo
