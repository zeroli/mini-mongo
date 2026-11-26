#pragma once

#include <cstdint>

#include "mongo/base/status.h"

namespace mongo {

// Maximum nesting of objects/arrays below the top-level document.
inline constexpr int kMaxBSONDepth = 200;

// Checks that `data` holds a structurally valid BSON document no longer than `maxLength` bytes.
// Every byte read by BSONElement must be inside the document, so untrusted input (network,
// disk) must pass this check before being wrapped in a BSONObj.
// Returns InvalidBSON for malformed bytes and Overflow when nesting exceeds kMaxBSONDepth.
Status validateBSON(const char* data, std::uint64_t maxLength);

} // namespace mongo
