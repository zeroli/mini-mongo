#pragma once

#include <string>
#include <string_view>

namespace mongo {

// The lock modes of MongoDB's multi-granularity locking (src/mongo/db/concurrency/lock_manager_defs.h).
// Intent modes (IS, IX) on a coarse resource announce that finer resources below it will be
// locked in S or X; they never conflict with each other.
enum LockMode {
    MODE_NONE = 0,
    MODE_IS = 1,  // Intent shared: will read something below.
    MODE_IX = 2,  // Intent exclusive: will write something below.
    MODE_S = 3,   // Shared: reads the whole resource.
    MODE_X = 4,   // Exclusive: writes the whole resource.
    kLockModesCount = 5,
};

// "IS", "IX", ...
const char* modeName(LockMode mode);

// serverStatus-style one-letter names: IS "r", IX "w", S "R", X "W".
const char* legacyModeName(LockMode mode);

// Whether two modes can be granted on the same resource at the same time:
//
//          IS   IX   S    X
//     IS   ok   ok   ok   -
//     IX   ok   ok   -    -
//     S    ok   -    ok   -
//     X    -    -    -    -
bool conflicts(LockMode requested, LockMode granted);

// Whether holding `held` already grants everything `requested` needs, e.g. X covers S and
// IX covers IS. A covered request on a held resource is recursive and never waits.
bool isModeCovered(LockMode requested, LockMode held);

// IS and S only read.
bool isSharedLockMode(LockMode mode);

// The resources form a hierarchy: an operation locks the global resource, then its database,
// then its collection, always in this order.
enum class ResourceType {
    kGlobal,
    kDatabase,
    kCollection,
};

const char* resourceTypeName(ResourceType type);

// A lockable resource. MongoDB hashes the name into 64 bits; mini-mongo keeps the name, which
// makes lockInfo readable.
class ResourceId {
public:
    ResourceId(ResourceType type, std::string name) : type_(type), name_(std::move(name)) {}

    static ResourceId global() {
        return ResourceId(ResourceType::kGlobal, "");
    }

    ResourceType type() const {
        return type_;
    }

    const std::string& name() const {
        return name_;
    }

    // "{Collection: test.users}"
    std::string toString() const;

    // Orders by type first, so sorting resources gives the hierarchical lock order.
    bool operator<(const ResourceId& other) const;
    bool operator==(const ResourceId& other) const {
        return type_ == other.type_ && name_ == other.name_;
    }
    bool operator!=(const ResourceId& other) const {
        return !(*this == other);
    }

private:
    ResourceType type_;
    std::string name_;
};

} // namespace mongo
