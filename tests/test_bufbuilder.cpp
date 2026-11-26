#include <string>

#include "check.hpp"
#include "mongo/base/data_view.h"
#include "mongo/bson/util/builder.h"
#include "mongo/util/assert_util.h"

using namespace mongo;

namespace {

void testAppend() {
    BufBuilder builder;
    builder.appendNum('x');
    builder.appendNum(1);
    builder.appendNum(2LL);
    builder.appendStr("ab");
    builder.appendStr("cd", false);
    CHECK_EQ(builder.len(), 1 + 4 + 8 + 3 + 2);
    CHECK_EQ(builder.buf()[0], 'x');
    CHECK_EQ(ConstDataView(builder.buf()).read<int>(1), 1);
    CHECK_EQ(ConstDataView(builder.buf()).read<long long>(5), 2LL);
    CHECK_EQ(std::string(builder.buf() + 13, 5), std::string("ab\0cd", 5));
}

void testGrowthKeepsContent() {
    BufBuilder builder(4);
    for (int i = 0; i < 10'000; ++i) {
        builder.appendNum(i);
    }
    CHECK_EQ(builder.len(), 40'000);
    CHECK_EQ(ConstDataView(builder.buf()).read<int>(4 * 9'999), 9'999);
}

void testSkipThenPatch() {
    BufBuilder builder;
    const int lengthOffset = builder.len();
    builder.skip(sizeof(int));
    builder.appendStr("payload");
    DataView(builder.buf() + lengthOffset).write(builder.len());
    CHECK_EQ(ConstDataView(builder.buf()).read<int>(), 12);
}

void testReservedBytes() {
    BufBuilder builder(8);
    builder.reserveBytes(1);
    builder.appendNum(1LL);  // Must grow: 8 bytes of data plus 1 reserved.
    builder.claimReservedBytes(1);
    builder.appendNum('!');
    CHECK_EQ(builder.len(), 9);
}

void testRelease() {
    BufBuilder builder;
    builder.appendStr("hello");
    SharedBuffer buffer = builder.release();
    CHECK_EQ(std::string(buffer.get()), std::string("hello"));
    CHECK_EQ(builder.len(), 0);
    builder.appendStr("again");
    CHECK_EQ(builder.len(), 6);
}

void testMaxSize() {
    BufBuilder builder;
    const std::string chunk(kBufferMaxSize / 2, 'x');
    builder.appendStr(chunk, false);
    builder.appendStr(chunk, false);
    CHECK_THROWS_CODE(builder.appendNum('!'), static_cast<ErrorCodes::Error>(13548));
}

} // namespace

int main() {
    testAppend();
    testGrowthKeepsContent();
    testSkipThenPatch();
    testReservedBytes();
    testRelease();
    testMaxSize();
    return testing::report("bufbuilder");
}
