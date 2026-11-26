#pragma once

#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include "mongo/bson/bsonobj.h"

namespace mongo {

// One committed unit of work as the journal stores it.
struct JournalEntry {
    // Log sequence number: increases by one per entry, across truncations too.
    long long lsn;
    std::vector<BSONObj> ops;
};

// The write-ahead log of the durable engine (MongoDB's journal, WiredTiger's log).
//
// Each commit appends one entry:
//
//     uint32 length    bytes after the 8-byte header
//     uint32 crc32c    of those bytes
//     int64  lsn
//     BSON   op...     e.g. {op: "put", ident: "collection-3", id: 7, data: BinData}
//
// An entry reaches the operating system before append() returns, so killing mongod loses
// nothing; it reaches the disk only at the next sync() (group commit). A crash in the middle of
// a write leaves a torn last entry, which recovery detects by its length or checksum and drops.
class Journal {
public:
    // Opens `path` for appending, creating it if needed.
    explicit Journal(std::string path);
    ~Journal();

    Journal(const Journal&) = delete;
    Journal& operator=(const Journal&) = delete;

    // Appends the ops of one unit of work and returns their LSN.
    long long append(const std::vector<BSONObj>& ops);

    // Makes everything appended so far durable.
    void sync();

    // Starts over with an empty file, after a checkpoint made its contents unnecessary.
    void truncate();

    long long lastLsn() const;

    // After recovery: the next entry gets lsn + 1.
    void setLastLsn(long long lsn);

    struct Contents {
        std::vector<JournalEntry> entries;
        // Bytes of intact entries; anything after them is a torn or corrupt tail.
        std::size_t validBytes = 0;
        std::size_t totalBytes = 0;
    };

    // Reads every intact entry from the start of the file, stopping at the first bad one.
    static Contents read(const std::string& path);

private:
    std::string path_;
    mutable std::mutex mutex_;
    std::FILE* file_;
    long long lastLsn_ = 0;
};

} // namespace mongo
