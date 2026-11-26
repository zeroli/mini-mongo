#include <filesystem>
#include <random>
#include <string>
#include <vector>

#include "check.hpp"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/storage/durable/file_io.h"
#include "mongo/db/storage/durable/journal.h"

using namespace mongo;

namespace {

namespace fs = std::filesystem;

// A fresh directory, removed again at the end of the test.
class TempDir {
public:
    TempDir() : path_(fs::temp_directory_path() / ("minimongo-journal-" + std::to_string(std::random_device()()))) {
        fs::create_directories(path_);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }

    std::string file(const char* name) const {
        return (path_ / name).string();
    }

private:
    fs::path path_;
};

std::vector<BSONObj> ops(int value) {
    return {BSON("op" << "put" << "v" << value), BSON("op" << "delete" << "v" << value + 1)};
}

void testRoundTrip() {
    TempDir dir;
    const std::string path = dir.file("journal");
    {
        Journal journal(path);
        CHECK_EQ(journal.append(ops(1)), 1LL);
        CHECK_EQ(journal.append(ops(3)), 2LL);
        CHECK_EQ(journal.append({}), 3LL);
        journal.sync();
    }
    const Journal::Contents contents = Journal::read(path);
    CHECK_EQ(contents.entries.size(), 3u);
    CHECK_EQ(contents.validBytes, contents.totalBytes);
    CHECK_EQ(contents.entries[1].lsn, 2LL);
    CHECK_EQ(contents.entries[1].ops.size(), 2u);
    CHECK_EQ(contents.entries[1].ops[1].toString(), std::string("{ op: \"delete\", v: 4 }"));
    CHECK(contents.entries[2].ops.empty());
    // A missing file is an empty journal.
    CHECK(Journal::read(dir.file("none")).entries.empty());
}

void testTornTailIsDropped() {
    TempDir dir;
    const std::string path = dir.file("journal");
    {
        Journal journal(path);
        journal.append(ops(1));
        journal.append(ops(2));
    }
    // A crash in the middle of writing the second entry.
    fs::resize_file(path, fs::file_size(path) - 3);
    const Journal::Contents contents = Journal::read(path);
    CHECK_EQ(contents.entries.size(), 1u);
    CHECK(contents.totalBytes > contents.validBytes);
}

void testCorruptEntryStopsReading() {
    TempDir dir;
    const std::string path = dir.file("journal");
    std::size_t firstEntrySize = 0;
    {
        Journal journal(path);
        journal.append(ops(1));
        journal.sync();
        firstEntrySize = static_cast<std::size_t>(fs::file_size(path));
        journal.append(ops(2));
        journal.append(ops(3));
    }
    std::string bytes = *FileIO::readFile(path);
    bytes[firstEntrySize + 20] ^= 0x01;  // A flipped bit inside the second entry.
    FileIO::writeFileAtomically(path, bytes);
    const Journal::Contents contents = Journal::read(path);
    // The checksum catches it; nothing after a bad entry can be trusted.
    CHECK_EQ(contents.entries.size(), 1u);
    CHECK_EQ(contents.validBytes, firstEntrySize);
}

void testTruncateKeepsLsnsGrowing() {
    TempDir dir;
    const std::string path = dir.file("journal");
    Journal journal(path);
    journal.append(ops(1));
    journal.append(ops(2));
    journal.truncate();
    CHECK_EQ(fs::file_size(path), 0u);
    CHECK_EQ(journal.append(ops(3)), 3LL);
    journal.setLastLsn(10);
    CHECK_EQ(journal.append(ops(4)), 11LL);
    const Journal::Contents contents = Journal::read(path);
    CHECK_EQ(contents.entries.size(), 2u);
    CHECK_EQ(contents.entries[0].lsn, 3LL);
    CHECK_EQ(contents.entries[1].lsn, 11LL);
}

} // namespace

int main() {
    testRoundTrip();
    testTornTailIsDropped();
    testCorruptEntryStopsReading();
    testTruncateKeepsLsnsGrowing();
    return testing::report("journal");
}
