#include "mongo/db/storage/durable/file_io.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <iostream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace mongo {

void FileIO::sync(std::FILE* file) {
    if (std::fflush(file) != 0) {
        fatal(std::string("fflush failed: ") + std::strerror(errno));
    }
#ifdef _WIN32
    const int result = _commit(_fileno(file));
#else
    const int result = fsync(fileno(file));
#endif
    if (result != 0) {
        fatal(std::string("fsync failed: ") + std::strerror(errno));
    }
}

void FileIO::renameReplace(const std::string& from, const std::string& to) {
#ifdef _WIN32
    if (!MoveFileExA(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        fatal("cannot rename " + from + " to " + to + ": error " + std::to_string(GetLastError()));
    }
#else
    if (std::rename(from.c_str(), to.c_str()) != 0) {
        fatal("cannot rename " + from + " to " + to + ": " + std::strerror(errno));
    }
#endif
}

void FileIO::writeFileAtomically(const std::string& path, const std::string& contents) {
    const std::string temporary = path + ".tmp";
    std::FILE* file = std::fopen(temporary.c_str(), "wb");
    if (!file) {
        fatal("cannot create " + temporary + ": " + std::strerror(errno));
    }
    if (std::fwrite(contents.data(), 1, contents.size(), file) != contents.size()) {
        fatal("cannot write " + temporary + ": " + std::strerror(errno));
    }
    sync(file);
    std::fclose(file);
    renameReplace(temporary, path);
}

std::optional<std::string> FileIO::readFile(const std::string& path) {
    std::FILE* file = std::fopen(path.c_str(), "rb");
    if (!file) {
        return std::nullopt;
    }
    std::string contents;
    char buffer[64 * 1024];
    std::size_t numRead = 0;
    while ((numRead = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
        contents.append(buffer, numRead);
    }
    const bool failed = std::ferror(file) != 0;
    std::fclose(file);
    if (failed) {
        fatal("cannot read " + path);
    }
    return contents;
}

void FileIO::fatal(const std::string& message) {
    std::cerr << "Fatal storage error: " << message << std::endl;
    std::abort();
}

} // namespace mongo
