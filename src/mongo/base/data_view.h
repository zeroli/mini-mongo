#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace mongo {

namespace data_view_detail {
template <std::size_t Size>
struct UnsignedOfSize;
template <>
struct UnsignedOfSize<1> {
    using type = std::uint8_t;
};
template <>
struct UnsignedOfSize<2> {
    using type = std::uint16_t;
};
template <>
struct UnsignedOfSize<4> {
    using type = std::uint32_t;
};
template <>
struct UnsignedOfSize<8> {
    using type = std::uint64_t;
};
} // namespace data_view_detail

// Reads unaligned little-endian values. BSON and the wire protocol are always little-endian,
// so going byte by byte keeps the code independent of the host byte order.
class ConstDataView {
public:
    explicit ConstDataView(const char* bytes) : bytes_(bytes) {}

    const char* view(std::size_t offset = 0) const {
        return bytes_ + offset;
    }

    template <typename T>
    T read(std::size_t offset = 0) const {
        static_assert(std::is_arithmetic_v<T>);
        using Bits = typename data_view_detail::UnsignedOfSize<sizeof(T)>::type;
        Bits bits = 0;
        for (std::size_t i = 0; i < sizeof(T); ++i) {
            bits |= static_cast<Bits>(static_cast<Bits>(static_cast<unsigned char>(bytes_[offset + i]))
                                      << (8 * i));
        }
        T value;
        std::memcpy(&value, &bits, sizeof(T));
        return value;
    }

private:
    const char* bytes_;
};

// Writes unaligned little-endian values.
class DataView : public ConstDataView {
public:
    explicit DataView(char* bytes) : ConstDataView(bytes), bytes_(bytes) {}

    template <typename T>
    void write(T value, std::size_t offset = 0) {
        static_assert(std::is_arithmetic_v<T>);
        using Bits = typename data_view_detail::UnsignedOfSize<sizeof(T)>::type;
        Bits bits;
        std::memcpy(&bits, &value, sizeof(T));
        for (std::size_t i = 0; i < sizeof(T); ++i) {
            bytes_[offset + i] = static_cast<char>((bits >> (8 * i)) & 0xFF);
        }
    }

private:
    char* bytes_;
};

} // namespace mongo
