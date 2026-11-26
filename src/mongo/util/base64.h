#pragma once

#include <string>
#include <string_view>

#include "mongo/base/status_with.h"

namespace mongo {
namespace base64 {

// Standard alphabet with '=' padding, as used by Extended JSON's $binary.
std::string encode(std::string_view data);

// Strict: length must be a multiple of 4 and padding may only appear at the end.
StatusWith<std::string> decode(std::string_view text);

} // namespace base64
} // namespace mongo
