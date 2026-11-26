#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include "mongo/base/status_with.h"

namespace mongo {
namespace hexblob {

// "01AB" style.
std::string encode(const void* data, std::size_t length);

// "01ab" style.
std::string encodeLower(const void* data, std::size_t length);

// Accepts upper and lower case; fails on odd length or non-hex characters.
StatusWith<std::string> decode(std::string_view hex);

bool isHexDigit(char c);

} // namespace hexblob
} // namespace mongo
