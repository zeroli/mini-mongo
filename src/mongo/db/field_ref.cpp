#include "mongo/db/field_ref.h"

#include <algorithm>
#include <ostream>

#include "mongo/util/assert_util.h"

namespace mongo {

FieldRef::FieldRef(std::string_view path) {
    parse(path);
}

void FieldRef::parse(std::string_view path) {
    parts_.clear();
    if (path.empty()) {
        return;
    }
    std::size_t start = 0;
    while (true) {
        const std::size_t dot = path.find('.', start);
        if (dot == std::string_view::npos) {
            parts_.emplace_back(path.substr(start));
            return;
        }
        parts_.emplace_back(path.substr(start, dot - start));
        start = dot + 1;
    }
}

std::string_view FieldRef::getPart(std::size_t index) const {
    invariant(index < parts_.size());
    return parts_[index];
}

void FieldRef::setPart(std::size_t index, std::string_view part) {
    invariant(index < parts_.size());
    parts_[index] = std::string(part);
}

void FieldRef::appendPart(std::string_view part) {
    parts_.emplace_back(part);
}

void FieldRef::removeLastPart() {
    invariant(!parts_.empty());
    parts_.pop_back();
}

bool FieldRef::isNumericPathComponentLenient(std::size_t index) const {
    const std::string_view part = getPart(index);
    return !part.empty() &&
        std::all_of(part.begin(), part.end(), [](char c) { return c >= '0' && c <= '9'; });
}

bool FieldRef::isNumericPathComponentStrict(std::size_t index) const {
    const std::string_view part = getPart(index);
    return isNumericPathComponentLenient(index) && (part.size() == 1 || part[0] != '0');
}

std::string FieldRef::dottedField(std::size_t offset) const {
    return dottedSubstring(offset, parts_.size());
}

std::string FieldRef::dottedSubstring(std::size_t start, std::size_t end) const {
    invariant(start <= end && end <= parts_.size());
    std::string result;
    for (std::size_t i = start; i < end; ++i) {
        if (i > start) {
            result += '.';
        }
        result += parts_[i];
    }
    return result;
}

bool FieldRef::equalsDottedField(std::string_view dottedField) const {
    return *this == FieldRef(dottedField);
}

bool FieldRef::isPrefixOf(const FieldRef& other) const {
    return numParts() < other.numParts() && commonPrefixSize(other) == numParts();
}

bool FieldRef::isPrefixOfOrEqualTo(const FieldRef& other) const {
    return isPrefixOf(other) || *this == other;
}

std::size_t FieldRef::commonPrefixSize(const FieldRef& other) const {
    const std::size_t limit = std::min(numParts(), other.numParts());
    std::size_t prefix = 0;
    while (prefix < limit && parts_[prefix] == other.parts_[prefix]) {
        ++prefix;
    }
    return prefix;
}

int FieldRef::compare(const FieldRef& other) const {
    const std::size_t prefix = commonPrefixSize(other);
    if (prefix < numParts() && prefix < other.numParts()) {
        return parts_[prefix] < other.parts_[prefix] ? -1 : 1;
    }
    return numParts() == other.numParts() ? 0 : numParts() < other.numParts() ? -1 : 1;
}

std::ostream& operator<<(std::ostream& stream, const FieldRef& fieldRef) {
    return stream << fieldRef.dottedField();
}

} // namespace mongo
