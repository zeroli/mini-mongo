#include "mongo/bson/json.h"

#include <charconv>
#include <cmath>
#include <functional>
#include <limits>
#include <optional>
#include <string>

#include "mongo/bson/bson_validate.h"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/util/base64.h"
#include "mongo/util/hex.h"

namespace mongo {

namespace {

bool isIdentifierStart(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$';
}

bool isIdentifierChar(char c) {
    return isIdentifierStart(c) || (c >= '0' && c <= '9');
}

bool isSpace(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

void appendUtf8(std::string& out, std::uint32_t codePoint) {
    if (codePoint < 0x80) {
        out += static_cast<char>(codePoint);
    } else if (codePoint < 0x800) {
        out += static_cast<char>(0xC0 | (codePoint >> 6));
        out += static_cast<char>(0x80 | (codePoint & 0x3F));
    } else if (codePoint < 0x10000) {
        out += static_cast<char>(0xE0 | (codePoint >> 12));
        out += static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (codePoint & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (codePoint >> 18));
        out += static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (codePoint & 0x3F));
    }
}

// A recursive-descent parser in the spirit of MongoDB's JParse (src/mongo/bson/json.cpp).
// Every method returns a Status; the builder receives elements as they are parsed.
class JParse {
public:
    explicit JParse(std::string_view input) : input_(input) {}

    Status parse(BSONObjBuilder& builder) {
        skipWhitespace();
        Status status = peek('[') ? array("", builder, false, 0) : object("", builder, false, 0);
        if (!status.isOK()) {
            return status;
        }
        skipWhitespace();
        if (position_ != input_.size()) {
            return parseError("Garbage at end of input");
        }
        return Status::OK();
    }

private:
    Status parseError(std::string_view message) const {
        return Status(ErrorCodes::FailedToParse,
                      std::string(message) + ": offset " + std::to_string(position_) + " of input");
    }

    void skipWhitespace() {
        while (position_ < input_.size() && isSpace(input_[position_])) {
            ++position_;
        }
    }

    bool peek(char c) {
        skipWhitespace();
        return position_ < input_.size() && input_[position_] == c;
    }

    bool accept(char c) {
        if (peek(c)) {
            ++position_;
            return true;
        }
        return false;
    }

    // Consumes `word` only if it is not immediately followed by an identifier character,
    // so that `trueish` is not read as `true`.
    bool acceptKeyword(std::string_view word) {
        skipWhitespace();
        if (input_.substr(position_, word.size()) != word) {
            return false;
        }
        const std::size_t after = position_ + word.size();
        if (after < input_.size() && isIdentifierChar(input_[after])) {
            return false;
        }
        position_ = after;
        return true;
    }

    Status expect(char c) {
        if (!accept(c)) {
            return parseError(std::string("Expecting '") + c + "'");
        }
        return Status::OK();
    }

    // ---- Objects and arrays ----

    Status object(std::string_view fieldName, BSONObjBuilder& builder, bool subObject, int depth) {
        if (depth > kMaxBSONDepth) {
            return parseError("JSON nested too deeply");
        }
        if (!accept('{')) {
            return parseError("Expecting '{'");
        }
        if (accept('}')) {
            if (subObject) {
                builder.append(fieldName, BSONObj());
            }
            return Status::OK();
        }

        std::string firstField;
        Status status = readFieldName(firstField);
        if (!status.isOK()) {
            return status;
        }
        if (status = expect(':'); !status.isOK()) {
            return status;
        }

        if (subObject && firstField[0] == '$') {
            if (auto special = specialObject(firstField, fieldName, builder)) {
                if (!special->isOK()) {
                    return *special;
                }
                return expect('}');
            }
        }

        if (subObject) {
            BSONObjBuilder sub(builder.subobjStart(fieldName));
            return objectBody(std::move(firstField), sub, depth);
        }
        return objectBody(std::move(firstField), builder, depth);
    }

    // Parses `value (, field: value)* }` after the first field name and colon were consumed.
    Status objectBody(std::string field, BSONObjBuilder& builder, int depth) {
        while (true) {
            Status status = value(field, builder, depth);
            if (!status.isOK()) {
                return status;
            }
            if (accept('}')) {
                return Status::OK();
            }
            if (!accept(',')) {
                return parseError("Expecting '}' or ','");
            }
            if (status = readFieldName(field); !status.isOK()) {
                return status;
            }
            if (status = expect(':'); !status.isOK()) {
                return status;
            }
        }
    }

    Status array(std::string_view fieldName, BSONObjBuilder& builder, bool subObject, int depth) {
        if (depth > kMaxBSONDepth) {
            return parseError("JSON nested too deeply");
        }
        if (!accept('[')) {
            return parseError("Expecting '['");
        }
        if (subObject) {
            BSONObjBuilder sub(builder.subarrayStart(fieldName));
            return arrayBody(sub, depth);
        }
        return arrayBody(builder, depth);
    }

    Status arrayBody(BSONObjBuilder& builder, int depth) {
        if (accept(']')) {
            return Status::OK();
        }
        for (int index = 0;; ++index) {
            Status status = value(std::to_string(index), builder, depth);
            if (!status.isOK()) {
                return status;
            }
            if (accept(']')) {
                return Status::OK();
            }
            if (!accept(',')) {
                return parseError("Expecting ']' or ','");
            }
        }
    }

    // ---- Values ----

    Status value(std::string_view fieldName, BSONObjBuilder& builder, int depth) {
        skipWhitespace();
        if (position_ >= input_.size()) {
            return parseError("Unexpected end of input");
        }
        const char c = input_[position_];
        if (c == '{') {
            return object(fieldName, builder, true, depth + 1);
        }
        if (c == '[') {
            return array(fieldName, builder, true, depth + 1);
        }
        if (c == '"' || c == '\'') {
            std::string text;
            Status status = quotedString(text);
            if (status.isOK()) {
                builder.append(fieldName, std::string_view(text));
            }
            return status;
        }
        if (c == '/') {
            return regex(fieldName, builder);
        }
        if (acceptKeyword("new")) {
            if (!acceptKeyword("Date")) {
                return parseError("Expecting 'Date' after 'new'");
            }
            return dateConstructor(fieldName, builder);
        }
        if (acceptKeyword("Date") || acceptKeyword("ISODate")) {
            return dateConstructor(fieldName, builder);
        }
        if (acceptKeyword("ObjectId")) {
            return objectIdConstructor(fieldName, builder);
        }
        if (acceptKeyword("NumberLong")) {
            return numberLongConstructor(fieldName, builder);
        }
        if (acceptKeyword("NumberInt")) {
            return numberIntConstructor(fieldName, builder);
        }
        if (acceptKeyword("Timestamp")) {
            return timestampConstructor(fieldName, builder);
        }
        if (acceptKeyword("UUID")) {
            return uuidConstructor(fieldName, builder);
        }
        if (acceptKeyword("true")) {
            builder.append(fieldName, true);
        } else if (acceptKeyword("false")) {
            builder.append(fieldName, false);
        } else if (acceptKeyword("null")) {
            builder.appendNull(fieldName);
        } else if (acceptKeyword("undefined")) {
            builder.append(fieldName, BSONUndefined);
        } else if (acceptKeyword("NaN")) {
            builder.append(fieldName, std::numeric_limits<double>::quiet_NaN());
        } else if (acceptKeyword("Infinity")) {
            builder.append(fieldName, std::numeric_limits<double>::infinity());
        } else if (acceptKeyword("-Infinity")) {
            builder.append(fieldName, -std::numeric_limits<double>::infinity());
        } else {
            return number(fieldName, builder);
        }
        return Status::OK();
    }

    // Reads a JSON number token and picks the narrowest BSON numeric type, like MongoDB.
    Status number(std::string_view fieldName, BSONObjBuilder& builder) {
        skipWhitespace();
        const std::size_t start = position_;
        bool isDouble = false;
        if (position_ < input_.size() && input_[position_] == '-') {
            ++position_;
        }
        const auto skipDigits = [this] {
            const std::size_t digitsStart = position_;
            while (position_ < input_.size() && input_[position_] >= '0' && input_[position_] <= '9') {
                ++position_;
            }
            return position_ > digitsStart;
        };
        if (!skipDigits()) {
            position_ = start;
            return parseError("Expecting a value (number, string, object, array, ...)");
        }
        if (position_ < input_.size() && input_[position_] == '.') {
            ++position_;
            isDouble = true;
            if (!skipDigits()) {
                return parseError("Expecting digits after '.'");
            }
        }
        if (position_ < input_.size() && (input_[position_] == 'e' || input_[position_] == 'E')) {
            ++position_;
            isDouble = true;
            if (position_ < input_.size() && (input_[position_] == '+' || input_[position_] == '-')) {
                ++position_;
            }
            if (!skipDigits()) {
                return parseError("Expecting digits in exponent");
            }
        }

        const char* first = input_.data() + start;
        const char* last = input_.data() + position_;
        if (!isDouble) {
            long long integer = 0;
            const auto result = std::from_chars(first, last, integer);
            if (result.ec == std::errc()) {
                if (integer >= std::numeric_limits<int>::min() &&
                    integer <= std::numeric_limits<int>::max()) {
                    builder.append(fieldName, static_cast<int>(integer));
                } else {
                    builder.append(fieldName, integer);
                }
                return Status::OK();
            }
            // Too large for 64 bits: fall back to double, as MongoDB does.
        }
        double floating = 0;
        const auto result = std::from_chars(first, last, floating);
        if (result.ec == std::errc::result_out_of_range) {
            return parseError("Value cannot fit in double");
        }
        builder.append(fieldName, floating);
        return Status::OK();
    }

    Status quotedString(std::string& out) {
        skipWhitespace();
        if (position_ >= input_.size() || (input_[position_] != '"' && input_[position_] != '\'')) {
            return parseError("Expecting quoted string");
        }
        const char quote = input_[position_++];
        out.clear();
        while (position_ < input_.size()) {
            const char c = input_[position_++];
            if (c == quote) {
                return Status::OK();
            }
            if (c != '\\') {
                out += c;
                continue;
            }
            if (position_ >= input_.size()) {
                break;
            }
            const char escaped = input_[position_++];
            switch (escaped) {
                case '"':
                case '\'':
                case '\\':
                case '/':
                    out += escaped;
                    break;
                case 'b':
                    out += '\b';
                    break;
                case 'f':
                    out += '\f';
                    break;
                case 'n':
                    out += '\n';
                    break;
                case 'r':
                    out += '\r';
                    break;
                case 't':
                    out += '\t';
                    break;
                case 'u': {
                    std::uint32_t codePoint = 0;
                    if (Status status = readHex4(codePoint); !status.isOK()) {
                        return status;
                    }
                    if (codePoint >= 0xD800 && codePoint <= 0xDBFF) {
                        // A UTF-16 surrogate pair encodes a code point above U+FFFF.
                        std::uint32_t low = 0;
                        if (input_.substr(position_, 2) != "\\u") {
                            return parseError("Expecting low surrogate");
                        }
                        position_ += 2;
                        if (Status status = readHex4(low); !status.isOK()) {
                            return status;
                        }
                        if (low < 0xDC00 || low > 0xDFFF) {
                            return parseError("Invalid low surrogate");
                        }
                        codePoint = 0x10000 + ((codePoint - 0xD800) << 10) + (low - 0xDC00);
                    } else if (codePoint >= 0xDC00 && codePoint <= 0xDFFF) {
                        return parseError("Unexpected low surrogate");
                    }
                    appendUtf8(out, codePoint);
                    break;
                }
                default:
                    return parseError(std::string("Invalid escape sequence \\") + escaped);
            }
        }
        return parseError("Unterminated string");
    }

    Status readHex4(std::uint32_t& value) {
        if (position_ + 4 > input_.size()) {
            return parseError("Expecting 4 hex digits after \\u");
        }
        auto decoded = hexblob::decode(input_.substr(position_, 4));
        if (!decoded.isOK()) {
            return parseError("Expecting 4 hex digits after \\u");
        }
        const std::string& bytes = decoded.getValue();
        value = (static_cast<unsigned char>(bytes[0]) << 8) | static_cast<unsigned char>(bytes[1]);
        position_ += 4;
        return Status::OK();
    }

    Status readFieldName(std::string& out) {
        skipWhitespace();
        if (peek('"') || peek('\'')) {
            Status status = quotedString(out);
            if (status.isOK() && out.find('\0') != std::string::npos) {
                return parseError("Field names cannot contain null bytes");
            }
            return status;
        }
        if (position_ >= input_.size() || !isIdentifierStart(input_[position_])) {
            return parseError("Expecting field name ([A-Za-z_$] or quoted string)");
        }
        const std::size_t start = position_;
        while (position_ < input_.size() && isIdentifierChar(input_[position_])) {
            ++position_;
        }
        out.assign(input_.substr(start, position_ - start));
        return Status::OK();
    }

    // Reads an optionally signed integer literal, or one inside quotes when `allowQuoted`.
    Status readInteger(long long& out, bool allowQuoted) {
        skipWhitespace();
        std::string text;
        if (allowQuoted && (peek('"') || peek('\''))) {
            if (Status status = quotedString(text); !status.isOK()) {
                return status;
            }
        } else {
            const std::size_t start = position_;
            if (position_ < input_.size() && input_[position_] == '-') {
                ++position_;
            }
            while (position_ < input_.size() && input_[position_] >= '0' && input_[position_] <= '9') {
                ++position_;
            }
            text.assign(input_.substr(start, position_ - start));
        }
        const auto result = std::from_chars(text.data(), text.data() + text.size(), out);
        if (result.ec != std::errc() || result.ptr != text.data() + text.size() || text.empty()) {
            return parseError("Expecting an integer");
        }
        return Status::OK();
    }

    Status regex(std::string_view fieldName, BSONObjBuilder& builder) {
        accept('/');
        std::string pattern;
        while (true) {
            if (position_ >= input_.size()) {
                return parseError("Unterminated regular expression");
            }
            const char c = input_[position_++];
            if (c == '/') {
                break;
            }
            if (c == '\\' && position_ < input_.size()) {
                const char next = input_[position_++];
                // `\/` is only needed to hide the delimiter; other escapes belong to the pattern.
                if (next != '/') {
                    pattern += '\\';
                }
                pattern += next;
                continue;
            }
            pattern += c;
        }
        std::string options;
        while (position_ < input_.size() && isIdentifierChar(input_[position_])) {
            options += input_[position_++];
        }
        return appendRegex(fieldName, builder, pattern, options);
    }

    Status appendRegex(std::string_view fieldName,
                       BSONObjBuilder& builder,
                       const std::string& pattern,
                       const std::string& options) {
        for (char option : options) {
            if (std::string_view("imxslu").find(option) == std::string_view::npos) {
                return parseError(std::string("Invalid regex option '") + option + "'");
            }
        }
        if (pattern.find('\0') != std::string::npos) {
            return parseError("Regular expressions cannot contain null bytes");
        }
        builder.appendRegex(fieldName, pattern, options);
        return Status::OK();
    }

    // ---- Shell constructors ----

    Status dateConstructor(std::string_view fieldName, BSONObjBuilder& builder) {
        if (Status status = expect('('); !status.isOK()) {
            return status;
        }
        Date_t date;
        if (peek('"') || peek('\'')) {
            std::string text;
            if (Status status = quotedString(text); !status.isOK()) {
                return status;
            }
            auto parsed = dateFromISOString(text);
            if (!parsed.isOK()) {
                return parseError(parsed.getStatus().reason());
            }
            date = parsed.getValue();
        } else {
            long long millis = 0;
            if (Status status = readInteger(millis, false); !status.isOK()) {
                return status;
            }
            date = Date_t::fromMillisSinceEpoch(millis);
        }
        builder.append(fieldName, date);
        return expect(')');
    }

    Status objectIdConstructor(std::string_view fieldName, BSONObjBuilder& builder) {
        if (Status status = expect('('); !status.isOK()) {
            return status;
        }
        if (accept(')')) {
            builder.append(fieldName, OID::gen());
            return Status::OK();
        }
        if (Status status = appendObjectId(fieldName, builder); !status.isOK()) {
            return status;
        }
        return expect(')');
    }

    Status appendObjectId(std::string_view fieldName, BSONObjBuilder& builder) {
        std::string hex;
        if (Status status = quotedString(hex); !status.isOK()) {
            return status;
        }
        auto oid = OID::parse(hex);
        if (!oid.isOK()) {
            return parseError(oid.getStatus().reason());
        }
        builder.append(fieldName, oid.getValue());
        return Status::OK();
    }

    Status numberLongConstructor(std::string_view fieldName, BSONObjBuilder& builder) {
        long long value = 0;
        if (Status status = expect('('); !status.isOK()) {
            return status;
        }
        if (Status status = readInteger(value, true); !status.isOK()) {
            return status;
        }
        builder.append(fieldName, value);
        return expect(')');
    }

    Status numberIntConstructor(std::string_view fieldName, BSONObjBuilder& builder) {
        long long value = 0;
        if (Status status = expect('('); !status.isOK()) {
            return status;
        }
        if (Status status = readInteger(value, true); !status.isOK()) {
            return status;
        }
        if (value < std::numeric_limits<int>::min() || value > std::numeric_limits<int>::max()) {
            return parseError("NumberInt out of range");
        }
        builder.append(fieldName, static_cast<int>(value));
        return expect(')');
    }

    Status timestampConstructor(std::string_view fieldName, BSONObjBuilder& builder) {
        long long seconds = 0;
        long long increment = 0;
        Status status = expect('(');
        if (status.isOK()) {
            status = readInteger(seconds, false);
        }
        if (status.isOK()) {
            status = expect(',');
        }
        if (status.isOK()) {
            status = readInteger(increment, false);
        }
        if (status.isOK()) {
            status = appendTimestamp(fieldName, builder, seconds, increment);
        }
        if (status.isOK()) {
            status = expect(')');
        }
        return status;
    }

    Status appendTimestamp(std::string_view fieldName,
                           BSONObjBuilder& builder,
                           long long seconds,
                           long long increment) {
        constexpr long long kMax = std::numeric_limits<std::uint32_t>::max();
        if (seconds < 0 || seconds > kMax || increment < 0 || increment > kMax) {
            return parseError("Timestamp fields must be 32-bit unsigned integers");
        }
        builder.append(fieldName,
                       Timestamp(static_cast<std::uint32_t>(seconds), static_cast<std::uint32_t>(increment)));
        return Status::OK();
    }

    Status uuidConstructor(std::string_view fieldName, BSONObjBuilder& builder) {
        if (Status status = expect('('); !status.isOK()) {
            return status;
        }
        std::string text;
        if (Status status = quotedString(text); !status.isOK()) {
            return status;
        }
        std::string hex;
        for (char c : text) {
            if (c != '-') {
                hex += c;
            }
        }
        auto bytes = hexblob::decode(hex);
        if (!bytes.isOK() || bytes.getValue().size() != 16) {
            return parseError("UUID must be 32 hex digits");
        }
        builder.appendBinData(fieldName, 16, newUUID, bytes.getValue().data());
        return expect(')');
    }

    // ---- Extended JSON wrappers ----

    // Parses `{ key: value, ... }` where `readValue(key)` consumes each value.
    Status readObjectFields(const std::function<Status(const std::string&)>& readValue) {
        if (Status status = expect('{'); !status.isOK()) {
            return status;
        }
        if (accept('}')) {
            return Status::OK();
        }
        while (true) {
            std::string key;
            Status status = readFieldName(key);
            if (status.isOK()) {
                status = expect(':');
            }
            if (status.isOK()) {
                status = readValue(key);
            }
            if (!status.isOK()) {
                return status;
            }
            if (accept('}')) {
                return Status::OK();
            }
            if (!accept(',')) {
                return parseError("Expecting '}' or ','");
            }
        }
    }

    // Returns nullopt when `firstField` is not an Extended JSON keyword, so that query operators
    // such as {$gt: 5} are parsed as ordinary objects.
    std::optional<Status> specialObject(const std::string& firstField,
                                        std::string_view fieldName,
                                        BSONObjBuilder& builder) {
        if (firstField == "$oid") {
            return appendObjectId(fieldName, builder);
        }
        if (firstField == "$date") {
            return dateObject(fieldName, builder);
        }
        if (firstField == "$numberInt") {
            return numberIntConstructorQuoted(fieldName, builder);
        }
        if (firstField == "$numberLong") {
            long long value = 0;
            Status status = readQuotedInteger(value);
            if (status.isOK()) {
                builder.append(fieldName, value);
            }
            return status;
        }
        if (firstField == "$numberDouble") {
            return numberDoubleObject(fieldName, builder);
        }
        if (firstField == "$minKey" || firstField == "$maxKey") {
            long long one = 0;
            Status status = readInteger(one, false);
            if (status.isOK() && one != 1) {
                status = parseError(firstField + " must be 1");
            }
            if (status.isOK()) {
                firstField == "$minKey" ? builder.append(fieldName, MINKEY)
                                        : builder.append(fieldName, MAXKEY);
            }
            return status;
        }
        if (firstField == "$undefined") {
            if (!acceptKeyword("true")) {
                return parseError("$undefined must be true");
            }
            builder.append(fieldName, BSONUndefined);
            return Status::OK();
        }
        if (firstField == "$timestamp") {
            long long seconds = -1;
            long long increment = -1;
            Status status = readObjectFields([&](const std::string& key) {
                if (key == "t") {
                    return readInteger(seconds, false);
                }
                if (key == "i") {
                    return readInteger(increment, false);
                }
                return parseError("Unexpected field in $timestamp: " + key);
            });
            if (!status.isOK()) {
                return status;
            }
            return appendTimestamp(fieldName, builder, seconds, increment);
        }
        if (firstField == "$regularExpression") {
            std::string pattern;
            std::string options;
            Status status = readObjectFields([&](const std::string& key) {
                if (key == "pattern") {
                    return quotedString(pattern);
                }
                if (key == "options") {
                    return quotedString(options);
                }
                return parseError("Unexpected field in $regularExpression: " + key);
            });
            if (!status.isOK()) {
                return status;
            }
            return appendRegex(fieldName, builder, pattern, options);
        }
        if (firstField == "$binary") {
            return binaryObject(fieldName, builder);
        }
        return std::nullopt;
    }

    Status readQuotedInteger(long long& value) {
        if (!peek('"') && !peek('\'')) {
            return parseError("Expecting quoted integer");
        }
        return readInteger(value, true);
    }

    Status numberIntConstructorQuoted(std::string_view fieldName, BSONObjBuilder& builder) {
        long long value = 0;
        Status status = readQuotedInteger(value);
        if (status.isOK() &&
            (value < std::numeric_limits<int>::min() || value > std::numeric_limits<int>::max())) {
            status = parseError("$numberInt out of range");
        }
        if (status.isOK()) {
            builder.append(fieldName, static_cast<int>(value));
        }
        return status;
    }

    Status numberDoubleObject(std::string_view fieldName, BSONObjBuilder& builder) {
        std::string text;
        if (Status status = quotedString(text); !status.isOK()) {
            return status;
        }
        double value = 0;
        if (text == "Infinity") {
            value = std::numeric_limits<double>::infinity();
        } else if (text == "-Infinity") {
            value = -std::numeric_limits<double>::infinity();
        } else if (text == "NaN") {
            value = std::numeric_limits<double>::quiet_NaN();
        } else {
            const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
            if (result.ec != std::errc() || result.ptr != text.data() + text.size()) {
                return parseError("Invalid $numberDouble: " + text);
            }
        }
        builder.append(fieldName, value);
        return Status::OK();
    }

    Status dateObject(std::string_view fieldName, BSONObjBuilder& builder) {
        Date_t date;
        if (peek('"') || peek('\'')) {
            std::string text;
            if (Status status = quotedString(text); !status.isOK()) {
                return status;
            }
            auto parsed = dateFromISOString(text);
            if (!parsed.isOK()) {
                return parseError(parsed.getStatus().reason());
            }
            date = parsed.getValue();
        } else if (peek('{')) {
            long long millis = 0;
            bool seen = false;
            Status status = readObjectFields([&](const std::string& key) {
                if (key != "$numberLong") {
                    return parseError("Expecting $numberLong in $date");
                }
                seen = true;
                return readQuotedInteger(millis);
            });
            if (!status.isOK()) {
                return status;
            }
            if (!seen) {
                return parseError("Expecting $numberLong in $date");
            }
            date = Date_t::fromMillisSinceEpoch(millis);
        } else {
            long long millis = 0;
            if (Status status = readInteger(millis, false); !status.isOK()) {
                return status;
            }
            date = Date_t::fromMillisSinceEpoch(millis);
        }
        builder.append(fieldName, date);
        return Status::OK();
    }

    // v2: {$binary: {base64: "...", subType: "hh"}}; legacy: {$binary: "...", $type: "hh"}.
    Status binaryObject(std::string_view fieldName, BSONObjBuilder& builder) {
        std::string encoded;
        std::string subType;
        if (peek('{')) {
            Status status = readObjectFields([&](const std::string& key) {
                if (key == "base64") {
                    return quotedString(encoded);
                }
                if (key == "subType") {
                    return quotedString(subType);
                }
                return parseError("Unexpected field in $binary: " + key);
            });
            if (!status.isOK()) {
                return status;
            }
        } else {
            std::string typeField;
            Status status = quotedString(encoded);
            if (status.isOK()) {
                status = expect(',');
            }
            if (status.isOK()) {
                status = readFieldName(typeField);
            }
            if (status.isOK() && typeField != "$type") {
                status = parseError("Expecting $type after $binary");
            }
            if (status.isOK()) {
                status = expect(':');
            }
            if (status.isOK()) {
                status = quotedString(subType);
            }
            if (!status.isOK()) {
                return status;
            }
        }

        auto data = base64::decode(encoded);
        if (!data.isOK()) {
            return parseError("Invalid base64 in $binary");
        }
        if (subType.size() == 1) {
            subType.insert(0, "0");
        }
        auto subTypeByte = hexblob::decode(subType);
        if (!subTypeByte.isOK() || subTypeByte.getValue().size() != 1) {
            return parseError("$binary subType must be one or two hex digits");
        }
        const std::string& bytes = data.getValue();
        builder.appendBinData(fieldName,
                              static_cast<int>(bytes.size()),
                              static_cast<BinDataType>(static_cast<unsigned char>(subTypeByte.getValue()[0])),
                              bytes.data());
        return Status::OK();
    }

    std::string_view input_;
    std::size_t position_ = 0;
};

} // namespace

BSONObj fromjson(std::string_view json) {
    std::size_t firstNonSpace = 0;
    while (firstNonSpace < json.size() && isSpace(json[firstNonSpace])) {
        ++firstNonSpace;
    }
    if (firstNonSpace == json.size()) {
        return BSONObj();
    }
    BSONObjBuilder builder;
    const Status status = JParse(json).parse(builder);
    if (!status.isOK()) {
        uasserted(16619, "code " + std::to_string(static_cast<int>(status.code())) + ": " +
                      status.codeString() + ": " + status.reason());
    }
    return builder.obj();
}

} // namespace mongo
