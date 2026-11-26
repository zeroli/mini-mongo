#include "mongo/db/namespace_string.h"

#include <ostream>

namespace mongo {

NamespaceString::NamespaceString(std::string_view ns) : ns_(ns) {}

NamespaceString::NamespaceString(std::string_view db, std::string_view coll) : ns_(db) {
    if (!coll.empty()) {
        ns_ += '.';
        ns_ += coll;
    }
}

std::string_view NamespaceString::db() const {
    const std::string_view ns(ns_);
    return ns.substr(0, ns.find('.'));
}

std::string_view NamespaceString::coll() const {
    const std::size_t dot = ns_.find('.');
    return dot == std::string::npos ? std::string_view() : std::string_view(ns_).substr(dot + 1);
}

bool NamespaceString::isValid() const {
    return validDBName(db()) && !coll().empty();
}

bool NamespaceString::isSystem() const {
    return coll().substr(0, 7) == "system.";
}

bool NamespaceString::validDBName(std::string_view db) {
    if (db.empty() || db.size() > kMaxDatabaseNameLength) {
        return false;
    }
    for (char c : db) {
        switch (c) {
            case '\0':
            case '/':
            case '\\':
            case '.':
            case ' ':
            case '"':
            case '$':
#ifdef _WIN32
            // Database names become directory names; these are illegal in Windows file names.
            case '*':
            case '<':
            case '>':
            case ':':
            case '|':
            case '?':
#endif
                return false;
            default:
                break;
        }
    }
    return true;
}

bool NamespaceString::validCollectionName(std::string_view coll) {
    if (coll.empty() || coll[0] == '.') {
        return false;
    }
    return coll.find_first_of(std::string_view("$\0", 2)) == std::string_view::npos;
}

std::ostream& operator<<(std::ostream& stream, const NamespaceString& nss) {
    return stream << nss.ns();
}

} // namespace mongo
