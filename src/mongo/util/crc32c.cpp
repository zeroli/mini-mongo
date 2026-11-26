#include "mongo/util/crc32c.h"

#include <array>

namespace mongo {

namespace {

// Byte-at-a-time table for the reflected Castagnoli polynomial. MongoDB uses SSE4.2 / ARMv8
// CRC instructions when available.
std::array<std::uint32_t, 256> makeTable() {
    std::array<std::uint32_t, 256> table{};
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t crc = i;
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 1) ? (crc >> 1) ^ 0x82F63B78u : crc >> 1;
        }
        table[i] = crc;
    }
    return table;
}

} // namespace

std::uint32_t crc32c(const void* data, std::size_t length) {
    static const std::array<std::uint32_t, 256> table = makeTable();
    const auto* bytes = static_cast<const unsigned char*>(data);
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < length; ++i) {
        crc = table[(crc ^ bytes[i]) & 0xFF] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

} // namespace mongo
