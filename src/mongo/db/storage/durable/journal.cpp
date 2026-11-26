#include "mongo/db/storage/durable/journal.h"

#include <cerrno>
#include <cstring>
#include <optional>

#include "mongo/bson/bson_validate.h"
#include "mongo/db/storage/durable/file_io.h"
#include "mongo/util/crc32c.h"

namespace mongo {

namespace {

constexpr std::size_t kHeaderSize = 8;

void appendLittleEndian(std::string& out, std::uint64_t value, int numBytes) {
    for (int i = 0; i < numBytes; ++i) {
        out.push_back(static_cast<char>((value >> (8 * i)) & 0xFF));
    }
}

std::uint64_t readLittleEndian(const char* data, int numBytes) {
    std::uint64_t value = 0;
    for (int i = 0; i < numBytes; ++i) {
        value |= static_cast<std::uint64_t>(static_cast<unsigned char>(data[i])) << (8 * i);
    }
    return value;
}

std::FILE* openForAppend(const std::string& path) {
    std::FILE* file = std::fopen(path.c_str(), "ab");
    if (!file) {
        FileIO::fatal("cannot open journal " + path + ": " + std::strerror(errno));
    }
    return file;
}

// Parses the payload of one entry; nullopt if the documents are not valid BSON.
std::optional<JournalEntry> parsePayload(const char* data, std::size_t size) {
    JournalEntry entry{static_cast<long long>(readLittleEndian(data, 8)), {}};
    std::size_t offset = 8;
    while (offset < size) {
        if (!validateBSON(data + offset, size - offset).isOK()) {
            return std::nullopt;
        }
        const BSONObj op(data + offset);
        entry.ops.push_back(op.getOwned());
        offset += static_cast<std::size_t>(op.objsize());
    }
    return entry;
}

} // namespace

Journal::Journal(std::string path) : path_(std::move(path)), file_(openForAppend(path_)) {}

Journal::~Journal() {
    std::fclose(file_);
}

long long Journal::append(const std::vector<BSONObj>& ops) {
    std::lock_guard<std::mutex> guard(mutex_);
    const long long lsn = lastLsn_ + 1;
    std::string payload;
    appendLittleEndian(payload, static_cast<std::uint64_t>(lsn), 8);
    for (const BSONObj& op : ops) {
        payload.append(op.objdata(), op.objsize());
    }
    std::string entry;
    appendLittleEndian(entry, payload.size(), 4);
    appendLittleEndian(entry, crc32c(payload.data(), payload.size()), 4);
    entry += payload;
    if (std::fwrite(entry.data(), 1, entry.size(), file_) != entry.size() || std::fflush(file_) != 0) {
        FileIO::fatal("cannot write journal " + path_ + ": " + std::strerror(errno));
    }
    lastLsn_ = lsn;
    return lsn;
}

void Journal::sync() {
    std::lock_guard<std::mutex> guard(mutex_);
    FileIO::sync(file_);
}

void Journal::truncate() {
    std::lock_guard<std::mutex> guard(mutex_);
    std::fclose(file_);
    file_ = std::fopen(path_.c_str(), "wb");
    if (!file_) {
        FileIO::fatal("cannot truncate journal " + path_ + ": " + std::strerror(errno));
    }
    FileIO::sync(file_);
}

long long Journal::lastLsn() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return lastLsn_;
}

void Journal::setLastLsn(long long lsn) {
    std::lock_guard<std::mutex> guard(mutex_);
    lastLsn_ = lsn;
}

Journal::Contents Journal::read(const std::string& path) {
    Contents contents;
    const std::optional<std::string> bytes = FileIO::readFile(path);
    if (!bytes) {
        return contents;
    }
    contents.totalBytes = bytes->size();
    std::size_t offset = 0;
    while (bytes->size() - offset >= kHeaderSize) {
        const char* header = bytes->data() + offset;
        const std::size_t length = readLittleEndian(header, 4);
        const auto checksum = static_cast<std::uint32_t>(readLittleEndian(header + 4, 4));
        if (length < 8 || length > bytes->size() - offset - kHeaderSize) {
            break;  // Torn: the entry was not completely written.
        }
        const char* payload = header + kHeaderSize;
        if (crc32c(payload, length) != checksum) {
            break;
        }
        auto entry = parsePayload(payload, length);
        if (!entry) {
            break;
        }
        contents.entries.push_back(std::move(*entry));
        offset += kHeaderSize + length;
    }
    contents.validBytes = offset;
    return contents;
}

} // namespace mongo
