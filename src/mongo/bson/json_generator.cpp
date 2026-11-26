// BSON -> Extended JSON v2. MongoDB's equivalents are bson/generator_extended_canonical_2_0_0.h
// and bson/generator_extended_relaxed_2_0_0.h.

#include <charconv>
#include <cmath>
#include <string>

#include "mongo/bson/bsonobj.h"
#include "mongo/util/assert_util.h"
#include "mongo/util/base64.h"
#include "mongo/util/hex.h"

namespace mongo {

namespace {

// Relaxed format prints dates as ISO-8601 only for years 1970..9999.
constexpr long long kMaxISODateMillis = 253'402'300'799'999LL;

void appendQuoted(std::string& out, std::string_view text) {
    static const char kHex[] = "0123456789abcdef";
    out += '"';
    for (char c : text) {
        switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    out += "\\u00";
                    out += kHex[(c >> 4) & 0xF];
                    out += kHex[c & 0xF];
                } else {
                    out += c;
                }
        }
    }
    out += '"';
}

// Shortest representation that parses back to the same double, always with '.' or an exponent.
std::string formatFiniteDouble(double value) {
    char buffer[32];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    std::string text(buffer, result.ptr);
    if (text.find_first_of(".e") == std::string::npos) {
        text += ".0";
    }
    return text;
}

void appendWrapped(std::string& out, std::string_view key, std::string_view quotedValue) {
    out += "{\"";
    out += key;
    out += "\":";
    out += quotedValue;
    out += '}';
}

std::string quoted(std::string_view text) {
    std::string out;
    appendQuoted(out, text);
    return out;
}

} // namespace

std::string BSONElement::jsonString(JsonStringFormat format, bool includeFieldName) const {
    std::string out;
    jsonString(out, format, includeFieldName);
    return out;
}

void BSONElement::jsonString(std::string& out, JsonStringFormat format, bool includeFieldName) const {
    const bool canonical = format == JsonStringFormat::ExtendedCanonicalV2_0_0;
    if (includeFieldName) {
        appendQuoted(out, fieldNameStringData());
        out += ':';
    }
    switch (type()) {
        case NumberDouble: {
            const double value = _numberDouble();
            if (std::isnan(value)) {
                appendWrapped(out, "$numberDouble", "\"NaN\"");
            } else if (std::isinf(value)) {
                appendWrapped(out, "$numberDouble", value > 0 ? "\"Infinity\"" : "\"-Infinity\"");
            } else if (canonical) {
                appendWrapped(out, "$numberDouble", quoted(formatFiniteDouble(value)));
            } else {
                out += formatFiniteDouble(value);
            }
            break;
        }
        case NumberInt:
            if (canonical) {
                appendWrapped(out, "$numberInt", quoted(std::to_string(_numberInt())));
            } else {
                out += std::to_string(_numberInt());
            }
            break;
        case NumberLong:
            if (canonical) {
                appendWrapped(out, "$numberLong", quoted(std::to_string(_numberLong())));
            } else {
                out += std::to_string(_numberLong());
            }
            break;
        case mongo::String:
            appendQuoted(out, valueStringData());
            break;
        case Object:
            embeddedObject().jsonString(out, format, false);
            break;
        case Array:
            embeddedObject().jsonString(out, format, true);
            break;
        case BinData: {
            int length;
            const char* data = binData(length);
            const auto subType = static_cast<unsigned char>(binDataType());
            out += "{\"$binary\":{\"base64\":";
            appendQuoted(out, base64::encode(std::string_view(data, length)));
            out += ",\"subType\":";
            appendQuoted(out, hexblob::encodeLower(&subType, 1));
            out += "}}";
            break;
        }
        case Undefined:
            appendWrapped(out, "$undefined", "true");
            break;
        case jstOID:
            appendWrapped(out, "$oid", quoted(_oid().toString()));
            break;
        case mongo::Bool:
            out += boolean() ? "true" : "false";
            break;
        case mongo::Date: {
            const long long millis = date().toMillisSinceEpoch();
            if (!canonical && millis >= 0 && millis <= kMaxISODateMillis) {
                appendWrapped(out, "$date", quoted(dateToISOStringUTC(date())));
            } else {
                std::string inner;
                appendWrapped(inner, "$numberLong", quoted(std::to_string(millis)));
                appendWrapped(out, "$date", inner);
            }
            break;
        }
        case jstNULL:
            out += "null";
            break;
        case RegEx:
            out += "{\"$regularExpression\":{\"pattern\":";
            appendQuoted(out, regex());
            out += ",\"options\":";
            appendQuoted(out, regexFlags());
            out += "}}";
            break;
        case bsonTimestamp: {
            const mongo::Timestamp value = timestamp();
            out += "{\"$timestamp\":{\"t\":" + std::to_string(value.getSecs()) +
                ",\"i\":" + std::to_string(value.getInc()) + "}}";
            break;
        }
        case MinKey:
            appendWrapped(out, "$minKey", "1");
            break;
        case MaxKey:
            appendWrapped(out, "$maxKey", "1");
            break;
        default:
            uasserted(ErrorCodes::NotImplemented,
                      std::string("jsonString does not support BSON type ") + typeName(type()));
    }
}

std::string BSONObj::jsonString(JsonStringFormat format, bool isArray) const {
    std::string out;
    jsonString(out, format, isArray);
    return out;
}

void BSONObj::jsonString(std::string& out, JsonStringFormat format, bool isArray) const {
    out += isArray ? '[' : '{';
    bool first = true;
    for (BSONElement element : *this) {
        if (!first) {
            out += ',';
        }
        first = false;
        element.jsonString(out, format, !isArray);
    }
    out += isArray ? ']' : '}';
}

} // namespace mongo
