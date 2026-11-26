#include <cstdint>
#include <string>

#include "check.hpp"
#include "mongo/base/data_view.h"

using namespace mongo;

namespace {

void testWriteIsLittleEndian() {
    char bytes[8] = {};
    DataView(bytes).write(0x01020304);
    CHECK_EQ(bytes[0], 0x04);
    CHECK_EQ(bytes[1], 0x03);
    CHECK_EQ(bytes[2], 0x02);
    CHECK_EQ(bytes[3], 0x01);
}

void testRoundTrip() {
    char bytes[16] = {};
    DataView view(bytes);
    view.write(-2);
    view.write(static_cast<long long>(-1234567890123LL), 4);
    CHECK_EQ(view.read<int>(), -2);
    CHECK_EQ(view.read<long long>(4), -1234567890123LL);

    // 5.05 is the double used in the bsonspec.org example: 33 33 33 33 33 33 14 40.
    view.write(5.05);
    CHECK_EQ(std::string(bytes, 8), std::string("\x33\x33\x33\x33\x33\x33\x14\x40", 8));
    CHECK_EQ(ConstDataView(bytes).read<double>(), 5.05);
}

void testUnalignedAccess() {
    char bytes[9] = {};
    DataView(bytes).write(static_cast<std::uint32_t>(0xDEADBEEF), 1);
    CHECK_EQ(ConstDataView(bytes).read<std::uint32_t>(1), 0xDEADBEEFu);
}

} // namespace

int main() {
    testWriteIsLittleEndian();
    testRoundTrip();
    testUnalignedAccess();
    return testing::report("data_view");
}
