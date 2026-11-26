#include <string>

#include "check.hpp"
#include "mongo/bson/bson_validate.h"
#include "mongo/bson/bsonobjbuilder.h"

using namespace mongo;

namespace {

template <std::size_t N>
std::string bytes(const char (&literal)[N]) {
    return std::string(literal, N - 1);
}

Status validate(const std::string& data) {
    return validateBSON(data.data(), data.size());
}

Status validate(const BSONObj& obj) {
    return validateBSON(obj.objdata(), obj.objsize());
}

void testValidDocuments() {
    CHECK(validate(BSONObj()).isOK());

    const char binary[] = {'\x00', '\x01'};
    BSONObjBuilder builder;
    builder.append("i", 1).append("l", 2LL).append("d", 3.5).append("s", "str");
    builder.append("b", true).append("n", BSONNULL).append("u", BSONUndefined);
    builder.append("min", MINKEY).append("max", MAXKEY);
    builder.append("date", Date_t::fromMillisSinceEpoch(5));
    builder.append("o", BSON("x" << BSON("y" << 1))).append("a", BSON_ARRAY(1 << "two"));
    builder.appendBinData("bin", 2, BinDataGeneral, binary);
    builder.appendRegex("re", "^x", "i");
    CHECK(validate(builder.obj()).isOK());
}

void testLengthProblems() {
    const std::string empty = bytes("\x05\x00\x00\x00\x00");
    CHECK(validate(empty).isOK());
    CHECK_EQ(validateBSON(empty.data(), 4).code(), ErrorCodes::InvalidBSON);

    // Declared size larger than the buffer.
    CHECK_EQ(validate(bytes("\x06\x00\x00\x00\x00")).code(), ErrorCodes::InvalidBSON);
    // Declared size below the minimum.
    CHECK_EQ(validate(bytes("\x04\x00\x00\x00\x00")).code(), ErrorCodes::InvalidBSON);
    // Negative size.
    CHECK_EQ(validate(bytes("\xff\xff\xff\xff\x00")).code(), ErrorCodes::InvalidBSON);
    // Not terminated by EOO.
    CHECK_EQ(validate(bytes("\x05\x00\x00\x00\x01")).code(), ErrorCodes::InvalidBSON);
}

void testStructureProblems() {
    // EOO type byte in the middle of the document.
    CHECK_EQ(validate(bytes("\x07\x00\x00\x00\x00\x00\x00")).code(), ErrorCodes::InvalidBSON);
    // Unknown type 0x30.
    CHECK_EQ(validate(bytes("\x08\x00\x00\x00\x30\x61\x00\x00")).code(), ErrorCodes::InvalidBSON);
    // Field name runs into the EOO.
    CHECK_EQ(validate(bytes("\x07\x00\x00\x00\x0a\x61\x00")).code(), ErrorCodes::InvalidBSON);
    // Int32 value truncated.
    CHECK_EQ(validate(bytes("\x0a\x00\x00\x00\x10\x61\x00\x01\x00\x00")).code(),
             ErrorCodes::InvalidBSON);
    // Bool must be 0 or 1.
    CHECK_EQ(validate(bytes("\x09\x00\x00\x00\x08\x61\x00\x02\x00")).code(),
             ErrorCodes::InvalidBSON);
}

void testStringProblems() {
    // {a: "x"} is 0e 00 00 00 02 61 00 02 00 00 00 78 00 00.
    CHECK(validate(bytes("\x0e\x00\x00\x00\x02\x61\x00\x02\x00\x00\x00\x78\x00\x00")).isOK());
    // String length points past the document.
    CHECK_EQ(validate(bytes("\x0e\x00\x00\x00\x02\x61\x00\x09\x00\x00\x00\x78\x00\x00")).code(),
             ErrorCodes::InvalidBSON);
    // String length of zero (must count the NUL).
    CHECK_EQ(validate(bytes("\x0e\x00\x00\x00\x02\x61\x00\x00\x00\x00\x00\x78\x00\x00")).code(),
             ErrorCodes::InvalidBSON);
    // Last string byte is not NUL.
    CHECK_EQ(validate(bytes("\x0e\x00\x00\x00\x02\x61\x00\x02\x00\x00\x00\x78\x79\x00")).code(),
             ErrorCodes::InvalidBSON);
}

void testNestedObjectProblems() {
    // {o: {}} is 0d 00 00 00 03 6f 00 05 00 00 00 00 00.
    CHECK(validate(bytes("\x0d\x00\x00\x00\x03\x6f\x00\x05\x00\x00\x00\x00\x00")).isOK());
    // Nested size claims to swallow the parent's EOO.
    const Status status = validate(bytes("\x0d\x00\x00\x00\x03\x6f\x00\x06\x00\x00\x00\x00\x00"));
    CHECK_EQ(status.code(), ErrorCodes::InvalidBSON);
    CHECK(status.reason().find("in field 'o'") == 0);
}

BSONObj nest(int levels) {
    BSONObj doc;
    for (int i = 0; i < levels; ++i) {
        doc = BSON("a" << doc);
    }
    return doc;
}

void testDepthLimit() {
    CHECK(validate(nest(kMaxBSONDepth)).isOK());
    CHECK_EQ(validate(nest(kMaxBSONDepth + 1)).code(), ErrorCodes::Overflow);
}

} // namespace

int main() {
    testValidDocuments();
    testLengthProblems();
    testStructureProblems();
    testStringProblems();
    testNestedObjectProblems();
    testDepthLimit();
    return testing::report("bson_validate");
}
