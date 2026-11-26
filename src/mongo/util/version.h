#pragma once

#include <string>

namespace mongo {

inline constexpr const char* kMiniMongoVersion = "0.11.0";

// The learning step this build corresponds to (see README.md).
inline constexpr int kCurrentStep = 11;

// Same prefix as `mongod --version` in MongoDB: "db version v<version>".
inline std::string versionString() {
    return std::string("db version v") + kMiniMongoVersion + " (mini-mongo step " +
        std::to_string(kCurrentStep) + ")";
}

} // namespace mongo
