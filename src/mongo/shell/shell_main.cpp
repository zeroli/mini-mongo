// The mini-mongo shell. MongoDB's equivalent is mongosh (formerly src/mongo/shell/dbshell.cpp).
// By default it connects to a mongod over TCP; --inproc runs a private in-process server instead.

#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/client/dbclient_connection.h"
#include "mongo/db/storage/ephemeral/ephemeral_kv_engine.h"
#include "mongo/shell/shell_session.h"
#include "mongo/util/assert_util.h"
#include "mongo/util/version.h"

namespace {

int usage() {
    std::cerr << "Usage: mongo [--host <addr>] [--port <n>] [--inproc] [--eval <statement>]... [--version]\n";
    return 1;
}

int run(mongo::ShellSession& session, const std::vector<std::string>& evalStatements) {
    if (!evalStatements.empty()) {
        for (const std::string& statement : evalStatements) {
            const std::string output = session.execute(statement);
            if (!output.empty()) {
                std::cout << output << '\n';
            }
        }
        return 0;
    }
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

} // namespace

int main(int argc, char* argv[]) {
    std::vector<std::string> evalStatements;
    std::string host = "127.0.0.1";
    int port = 27017;
    bool inProcess = false;
    for (int i = 1; i < argc; ++i) {
        const std::string option = argv[i];
        if (option == "--version") {
            std::cout << "MongoDB shell version v" << mongo::kMiniMongoVersion << " (mini-mongo step "
                      << mongo::kCurrentStep << ")\n";
            return 0;
        }
        if (option == "--eval" && i + 1 < argc) {
            evalStatements.emplace_back(argv[++i]);
        } else if (option == "--host" && i + 1 < argc) {
            host = argv[++i];
        } else if (option == "--port" && i + 1 < argc) {
            port = std::atoi(argv[++i]);
        } else if (option == "--inproc") {
            inProcess = true;
        } else {
            return usage();
        }
    }

    if (inProcess) {
        mongo::ServiceContext service(std::make_unique<mongo::EphemeralKVEngine>());
        mongo::ShellSession session(&service);
        if (evalStatements.empty()) {
            std::cout << "mini-mongo shell (in-process server, data is not persisted). Type 'help'.\n";
        }
        return run(session, evalStatements);
    }

    std::unique_ptr<mongo::DBClientConnection> connection;
    try {
        connection = mongo::DBClientConnection::connect(host, port, "mini-mongo shell");
    } catch (const mongo::DBException& exception) {
        std::cerr << "MongoNetworkError: " << exception.reason() << '\n';
        return 1;
    }
    if (evalStatements.empty()) {
        const mongo::BSONObj buildInfo = connection->runCommandChecked("admin", BSON("buildInfo" << 1));
        std::cout << "Connecting to: mongodb://" << connection->serverAddress() << "/\n"
                  << "Using MongoDB: " << buildInfo["version"].str() << "\n"
                  << "Using mini-mongo shell: " << mongo::kMiniMongoVersion << "\n";
    }
    mongo::ShellSession session(std::move(connection));
    return run(session, evalStatements);
}
