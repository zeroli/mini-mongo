#include "mongo/db/concurrency/lock_manager_defs.h"

#include <tuple>

namespace mongo {

namespace {

constexpr int bit(LockMode mode) {
    return 1 << mode;
}

// For each mode, the granted modes it conflicts with (MongoDB's LockConflictsTable).
constexpr int kConflictsTable[kLockModesCount] = {
    0,                                                       // MODE_NONE
    bit(MODE_X),                                             // MODE_IS
    bit(MODE_S) | bit(MODE_X),                               // MODE_IX
    bit(MODE_IX) | bit(MODE_X),                              // MODE_S
    bit(MODE_IS) | bit(MODE_IX) | bit(MODE_S) | bit(MODE_X), // MODE_X
};

// For each held mode, the requested modes it already grants (MongoDB's LockModesCoverage).
constexpr int kCoverageTable[kLockModesCount] = {
    bit(MODE_NONE),                                                          // MODE_NONE
    bit(MODE_NONE) | bit(MODE_IS),                                           // MODE_IS
    bit(MODE_NONE) | bit(MODE_IS) | bit(MODE_IX),                            // MODE_IX
    bit(MODE_NONE) | bit(MODE_IS) | bit(MODE_S),                             // MODE_S
    bit(MODE_NONE) | bit(MODE_IS) | bit(MODE_IX) | bit(MODE_S) | bit(MODE_X), // MODE_X
};

} // namespace

const char* modeName(LockMode mode) {
    static constexpr const char* kNames[kLockModesCount] = {"NONE", "IS", "IX", "S", "X"};
    return kNames[mode];
}

const char* legacyModeName(LockMode mode) {
    static constexpr const char* kNames[kLockModesCount] = {"", "r", "w", "R", "W"};
    return kNames[mode];
}

bool conflicts(LockMode requested, LockMode granted) {
    return (kConflictsTable[requested] & bit(granted)) != 0;
}

bool isModeCovered(LockMode requested, LockMode held) {
    return (kCoverageTable[held] & bit(requested)) != 0;
}

bool isSharedLockMode(LockMode mode) {
    return mode == MODE_IS || mode == MODE_S;
}

const char* resourceTypeName(ResourceType type) {
    switch (type) {
        case ResourceType::kGlobal:
            return "Global";
        case ResourceType::kDatabase:
            return "Database";
        case ResourceType::kCollection:
            return "Collection";
    }
    return "Unknown";
}

std::string ResourceId::toString() const {
    std::string result = std::string("{") + resourceTypeName(type_);
    if (!name_.empty()) {
        result += ": " + name_;
    }
    return result + "}";
}

bool ResourceId::operator<(const ResourceId& other) const {
    return std::tie(type_, name_) < std::tie(other.type_, other.name_);
}

} // namespace mongo
