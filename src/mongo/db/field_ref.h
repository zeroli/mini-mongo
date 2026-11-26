#pragma once

#include <cstddef>
#include <iosfwd>
#include <string>
#include <string_view>
#include <vector>

namespace mongo {

// A dotted field path such as "a.b.0.c", split into parts. Used by queries, updates, projections
// and indexes to talk about nested fields. Empty parts ("a..b") are kept; callers that need
// stricter rules validate separately.
class FieldRef {
public:
    FieldRef() = default;
    explicit FieldRef(std::string_view path);

    // Replaces the content with the parts of `path`; "" has zero parts.
    void parse(std::string_view path);

    std::size_t numParts() const {
        return parts_.size();
    }

    std::string_view getPart(std::size_t index) const;

    void setPart(std::size_t index, std::string_view part);
    void appendPart(std::string_view part);
    void removeLastPart();

    // "0", "12": digits without leading zeros; how MongoDB decides that a part is an array index.
    bool isNumericPathComponentStrict(std::size_t index) const;
    // Any non-empty run of digits, including "01".
    bool isNumericPathComponentLenient(std::size_t index) const;

    // Parts [offset, numParts) joined with '.'.
    std::string dottedField(std::size_t offset = 0) const;
    // Parts [start, end) joined with '.'.
    std::string dottedSubstring(std::size_t start, std::size_t end) const;

    bool equalsDottedField(std::string_view dottedField) const;

    // "a" is a prefix of "a.b" but not of "a" or "ab".
    bool isPrefixOf(const FieldRef& other) const;
    bool isPrefixOfOrEqualTo(const FieldRef& other) const;

    // Number of leading parts shared with `other`.
    std::size_t commonPrefixSize(const FieldRef& other) const;

    // Part-by-part comparison, so "a" < "a.b" < "a0" < "b".
    int compare(const FieldRef& other) const;

    friend bool operator==(const FieldRef& left, const FieldRef& right) {
        return left.compare(right) == 0;
    }
    friend bool operator!=(const FieldRef& left, const FieldRef& right) {
        return left.compare(right) != 0;
    }
    friend bool operator<(const FieldRef& left, const FieldRef& right) {
        return left.compare(right) < 0;
    }

private:
    // MongoDB stores offsets into one string to avoid allocations; separate strings are simpler.
    std::vector<std::string> parts_;
};

std::ostream& operator<<(std::ostream& stream, const FieldRef& fieldRef);

} // namespace mongo
