#include "mongo/util/hex.h"

namespace mongo {
namespace hexblob {

namespace {

std::string encodeWithDigits(const void* data, std::size_t length, const char* digits) {
    const auto* bytes = static_cast<const unsigned char*>(data);
    std::string out;
    out.reserve(length * 2);
    for (std::size_t i = 0; i < length; ++i) {
        out += digits[bytes[i] >> 4];
        out += digits[bytes[i] & 0xF];
    }
    return out;
}

int hexValue(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

} // namespace

std::string encode(const void* data, std::size_t length) {
    return encodeWithDigits(data, length, "0123456789ABCDEF");
}

std::string encodeLower(const void* data, std::size_t length) {
    return encodeWithDigits(data, length, "0123456789abcdef");
}

bool isHexDigit(char c) {
    return hexValue(c) >= 0;
}

StatusWith<std::string> decode(std::string_view hex) {
    if (hex.size() % 2 != 0) {
        return Status(ErrorCodes::FailedToParse, "hex string has odd length");
    }
    std::string out;
    out.reserve(hex.size() / 2);
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        const int high = hexValue(hex[i]);
        const int low = hexValue(hex[i + 1]);
        if (high < 0 || low < 0) {
            return Status(ErrorCodes::FailedToParse,
                          "invalid hex character in: " + std::string(hex));
        }
        out += static_cast<char>(high * 16 + low);
    }
    return out;
}

} // namespace hexblob
} // namespace mongo
