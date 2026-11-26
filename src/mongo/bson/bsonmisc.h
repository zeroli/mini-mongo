#pragma once

namespace mongo {

// Tag values for BSON types that carry no payload: `BSON("a" << BSONNULL << "b" << MAXKEY)`.
struct NullLabeler {};
struct UndefinedLabeler {};
struct MinKeyLabeler {};
struct MaxKeyLabeler {};

inline constexpr NullLabeler BSONNULL{};
inline constexpr UndefinedLabeler BSONUndefined{};
inline constexpr MinKeyLabeler MINKEY{};
inline constexpr MaxKeyLabeler MAXKEY{};

} // namespace mongo
