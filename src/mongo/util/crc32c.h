#pragma once

#include <cstddef>
#include <cstdint>

namespace mongo {

// CRC-32C (Castagnoli), the checksum OP_MSG messages may carry.
std::uint32_t crc32c(const void* data, std::size_t length);

} // namespace mongo
