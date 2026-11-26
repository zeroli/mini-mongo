#include <string>

#include "check.hpp"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/util/assert_util.h"

using namespace mongo;

namespace {

std::string bytesOf(const BSONObj& obj) {
    return std::string(obj.objdata(), obj.objsize());
}

template <std::size_t N>
std::string literal(const char (&bytes)[N]) {
    return std::string(bytes, N - 1);
}

void testEmptyObject() {
    CHECK_EQ(BSONObj().hexDump(), std::string("05 00 00 00 00"));
    CHECK(BSONObj().isEmpty());
    BSONObj built = BSONObjBuilder().obj();
    CHECK(built.binaryEqual(BSONObj()));
    CHECK(built.isOwned());
}

// Examples from bsonspec.org/faq.html.
void testSpecHelloWorld() {
    BSONObjBuilder builder;
    builder.append("hello", "world");
    BSONObj obj = builder.obj();
    CHECK_EQ(obj.objsize(), 0x16);
    CHECK_EQ(obj.hexDump(),
             std::string("16 00 00 00 02 68 65 6c 6c 6f 00 06 00 00 00 77 6f 72 6c 64 00 00"));
}

void testSpecAwesome() {
    BSONObj obj = BSON("BSON" << BSON_ARRAY("awesome" << 5.05 << 1986));
    CHECK_EQ(bytesOf(obj),
             literal("\x31\x00\x00\x00"
                     "\x04" "BSON\x00"
                     "\x26\x00\x00\x00"
                     "\x02" "0\x00" "\x08\x00\x00\x00" "awesome\x00"
                     "\x01" "1\x00" "\x33\x33\x33\x33\x33\x33\x14\x40"
                     "\x10" "2\x00" "\xc2\x07\x00\x00"
                     "\x00"
                     "\x00"));
}

void testScalarTypes() {
    CHECK_EQ(BSON("a" << 1).hexDump(), std::string("0c 00 00 00 10 61 00 01 00 00 00 00"));
    CHECK_EQ(BSON("a" << 1LL).hexDump(),
             std::string("10 00 00 00 12 61 00 01 00 00 00 00 00 00 00 00"));
    CHECK_EQ(BSON("a" << true).hexDump(), std::string("09 00 00 00 08 61 00 01 00"));
    CHECK_EQ(BSON("a" << BSONNULL).hexDump(), std::string("08 00 00 00 0a 61 00 00"));
    CHECK_EQ(BSON("a" << BSONUndefined).hexDump(), std::string("08 00 00 00 06 61 00 00"));
    CHECK_EQ(BSON("a" << MINKEY).hexDump(), std::string("08 00 00 00 ff 61 00 00"));
    CHECK_EQ(BSON("a" << MAXKEY).hexDump(), std::string("08 00 00 00 7f 61 00 00"));
    CHECK_EQ(BSON("a" << Date_t::fromMillisSinceEpoch(1000)).hexDump(),
             std::string("10 00 00 00 09 61 00 e8 03 00 00 00 00 00 00 00"));
}

void testStringOverloads() {
    const std::string value = "x";
    const BSONObj expected = BSON("s" << "x");
    CHECK(BSON("s" << value).binaryEqual(expected));
    CHECK(BSON("s" << std::string_view("x")).binaryEqual(expected));

    // Strings are length-prefixed, so embedded NULs survive.
    BSONObjBuilder builder;
    builder.append("s", std::string_view("a\0b", 3));
    CHECK_EQ(builder.obj().hexDump(), std::string("10 00 00 00 02 73 00 04 00 00 00 61 00 62 00 00"));
}

void testBinDataAndRegex() {
    const char data[] = {'\x01', '\x02'};
    BSONObjBuilder builder;
    builder.appendBinData("b", 2, BinDataGeneral, data);
    builder.appendRegex("r", "^a", "i");
    CHECK_EQ(builder.obj().hexDump(),
             std::string("17 00 00 00 05 62 00 02 00 00 00 00 01 02 0b 72 00 5e 61 00 69 00 00"));
}

void testNestedWithSubBuilder() {
    BSONObjBuilder builder;
    builder.append("name", "Alice");
    {
        BSONObjBuilder address(builder.subobjStart("address"));
        address.append("city", "Paris");
        // No done(): the destructor finishes the sub-object.
    }
    {
        BSONArrayBuilder tags(builder.subarrayStart("tags"));
        tags << "a" << "b";
        tags.done();
    }
    builder.append("age", 30);
    const BSONObj viaSubBuilders = builder.obj();

    const BSONObj viaMacros = BSON("name" << "Alice" << "address" << BSON("city" << "Paris")
                                          << "tags" << BSON_ARRAY("a" << "b") << "age" << 30);
    CHECK(viaSubBuilders.binaryEqual(viaMacros));
}

void testArrayOfObjects() {
    BSONArrayBuilder array;
    {
        BSONObjBuilder element(array.subobjStart());
        element.append("x", 1);
    }
    array.append(BSON("x" << 2));
    CHECK_EQ(array.arrSize(), 2);
    const BSONObj built = BSON("items" << array.arr());
    const BSONObj expected = BSON("items" << BSON_ARRAY(BSON("x" << 1) << BSON("x" << 2)));
    CHECK(built.binaryEqual(expected));
}

void testOwnership() {
    const BSONObj owned = BSON("a" << 1);
    CHECK(owned.isOwned());

    const BSONObj view(owned.objdata());
    CHECK(!view.isOwned());
    const BSONObj copy = view.getOwned();
    CHECK(copy.isOwned());
    CHECK(copy.objdata() != owned.objdata());
    CHECK(copy.binaryEqual(owned));
}

void testInvalidFieldName() {
    BSONObjBuilder builder;
    CHECK_THROWS_CODE(builder.append(std::string_view("a\0b", 3), 1), ErrorCodes::BadValue);
}

} // namespace

int main() {
    testEmptyObject();
    testSpecHelloWorld();
    testSpecAwesome();
    testScalarTypes();
    testStringOverloads();
    testBinDataAndRegex();
    testNestedWithSubBuilder();
    testArrayOfObjects();
    testOwnership();
    testInvalidFieldName();
    return testing::report("bsonobjbuilder");
}
