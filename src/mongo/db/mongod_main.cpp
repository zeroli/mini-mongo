// Entry point of the mini-mongo server. MongoDB's equivalent is src/mongo/db/mongod_main.cpp.

#include <iostream>
#include <string>

#include "mongo/util/assert_util.h"
#include "mongo/util/version.h"

namespace mongo {
namespace {

void printHelp() {
    std::cout << "Usage: mongod [options]\n"
                 "  --help      show this usage information\n"
                 "  --version   show version information\n";
}

int mongodMain(int argc, char* argv[]) {
    for (int i = 1; i < argc; ++i) {
        const std::string option{argv[i]};
        if (option == "--help" || option == "-h") {
            printHelp();
            return 0;
        }
        if (option == "--version") {
            std::cout << versionString() << '\n';
            return 0;
        }
        uasserted(ErrorCodes::BadValue, "unrecognised option: " + option);
    }
    uasserted(ErrorCodes::NotImplemented, "the server is not implemented yet");
}

} // namespace
} // namespace mongo

int main(int argc, char* argv[]) {
    try {
        return mongo::mongodMain(argc, argv);
    } catch (const mongo::DBException& exception) {
        std::cerr << "Error: " << exception.what() << '\n';
        return 1;
    }
}
