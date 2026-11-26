// The mini-mongo shell. MongoDB's equivalent is mongosh (formerly src/mongo/shell/dbshell.cpp).
// Until networking arrives in Step 14 it runs the server in-process on the ephemeral engine,
// so data lives only as long as the shell.

#include <iostream>
#include <string>
#include <vector>

#include "mongo/db/storage/ephemeral/ephemeral_kv_engine.h"
#include "mongo/shell/shell_session.h"
#include "mongo/util/version.h"

int main(int argc, char* argv[]) {
    std::vector<std::string> evalStatements;
    for (int i = 1; i < argc; ++i) {
        const std::string option = argv[i];
        if (option == "--version") {
            std::cout << "MongoDB shell version v" << mongo::kMiniMongoVersion << " (mini-mongo step "
                      << mongo::kCurrentStep << ")\n";
            return 0;
        }
        if (option == "--eval" && i + 1 < argc) {
            evalStatements.emplace_back(argv[++i]);
            continue;
        }
        std::cerr << "Usage: mongo [--version] [--eval <statement>]...\n";
        return 1;
    }

    mongo::ServiceContext service(std::make_unique<mongo::EphemeralKVEngine>());
    mongo::ShellSession session(&service);

    if (!evalStatements.empty()) {
        for (const std::string& statement : evalStatements) {
            const std::string output = session.execute(statement);
            if (!output.empty()) {
                std::cout << output << '\n';
            }
        }
        return 0;
    }

    std::cout << "mini-mongo shell (in-process, data is not persisted). Type 'help'.\n";
    std::string line;
    while (!session.exitRequested()) {
        std::cout << session.currentDb() << "> " << std::flush;
        if (!std::getline(std::cin, line)) {
            break;
        }
        const std::string output = session.execute(line);
        if (!output.empty()) {
            std::cout << output << '\n';
        }
    }
    return 0;
}
