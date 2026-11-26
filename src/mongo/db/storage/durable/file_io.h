#pragma once

#include <cstdio>
#include <optional>
#include <string>

namespace mongo {

// The few file operations a durable storage engine needs beyond <cstdio>.
class FileIO {
public:
    // Forces the bytes already written to `file` (and flushed from the stdio buffer) to the disk:
    // fsync on POSIX, _commit on Windows.
    static void sync(std::FILE* file);

    // Replaces `to` with `from` in one step: a crash leaves either the old or the new file.
    static void renameReplace(const std::string& from, const std::string& to);

    // Writes `path` so that a crash never leaves a half-written file: write a temporary file,
    // sync it, then rename it over `path`.
    static void writeFileAtomically(const std::string& path, const std::string& contents);

    // The whole file, or nullopt if it does not exist.
    static std::optional<std::string> readFile(const std::string& path);

    // Prints the error and aborts: after a failed write the engine no longer knows what is on
    // disk, so continuing could acknowledge writes that are lost (MongoDB's fassert).
    [[noreturn]] static void fatal(const std::string& message);
};

} // namespace mongo
