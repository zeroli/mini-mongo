#pragma once

#include <cstddef>
#include <iosfwd>
#include <string>
#include <string_view>

namespace mongo {

// A namespace "db.collection". The database is everything before the first '.', so collection
// names may themselves contain dots ("test.system.users" is collection "system.users" in "test").
class NamespaceString {
public:
    static constexpr std::size_t kMaxDatabaseNameLength = 63;
    static constexpr std::size_t kMaxNsCollectionLength = 255;

    NamespaceString() = default;

    // "db.coll", or just "db" for a namespace without a collection.
    explicit NamespaceString(std::string_view ns);
    NamespaceString(std::string_view db, std::string_view coll);

    const std::string& ns() const {
        return ns_;
    }

    std::string_view db() const;
    std::string_view coll() const;

    bool isEmpty() const {
        return ns_.empty();
    }

    // A valid database name and a non-empty collection name.
    bool isValid() const;

    // Collections such as "system.users" are reserved for the server.
    bool isSystem() const;

    const std::string& toString() const {
        return ns_;
    }

    // Non-empty, at most 63 bytes, none of `/\. "$` or NUL (plus `*<>:|?` on Windows).
    static bool validDBName(std::string_view db);

    // Non-empty, does not start with '.', contains neither '$' nor NUL.
    static bool validCollectionName(std::string_view coll);

    friend bool operator==(const NamespaceString& left, const NamespaceString& right) {
        return left.ns_ == right.ns_;
    }
    friend bool operator!=(const NamespaceString& left, const NamespaceString& right) {
        return left.ns_ != right.ns_;
    }
    friend bool operator<(const NamespaceString& left, const NamespaceString& right) {
        return left.ns_ < right.ns_;
    }

private:
    std::string ns_;
};

std::ostream& operator<<(std::ostream& stream, const NamespaceString& nss);

} // namespace mongo
