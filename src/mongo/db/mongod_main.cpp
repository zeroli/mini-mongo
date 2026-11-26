// Entry point of the mini-mongo server. MongoDB's equivalent is src/mongo/db/mongod_main.cpp.

#include <csignal>
#include <iostream>
#include <string>

#include "mongo/db/service_context.h"
#include "mongo/db/storage/ephemeral/ephemeral_kv_engine.h"
#include "mongo/transport/transport_server.h"
#include "mongo/util/assert_util.h"
#include "mongo/util/version.h"

namespace mongo {
namespace {

// The handler may only touch lock-free state; requestShutdown() just sets an atomic flag.
ServiceContext* gServiceForSignals = nullptr;

void handleSignal(int) {
    if (gServiceForSignals) {
        gServiceForSignals->requestShutdown();
    }
}

void printHelp() {
    std::cout << "Usage: mongod [options]\n"
                 "  --port <n>        listen on port n (default 27017; 0 picks a free port)\n"
                 "  --bind_ip <addr>  listen on this IPv4 address (default 127.0.0.1)\n"
                 "  --help            show this usage information\n"
                 "  --version         show version information\n";
}

int parsePort(const std::string& text) {
    try {
        const int port = std::stoi(text);
        uassert(ErrorCodes::BadValue, "port must be between 0 and 65535: " + text, port >= 0 && port <= 65535);
        return port;
    } catch (const std::logic_error&) {
        uasserted(ErrorCodes::BadValue, "invalid port: " + text);
    }
}

int mongodMain(int argc, char* argv[]) {
    int port = 27017;
    std::string bindIp = "127.0.0.1";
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
        if (option == "--port" && i + 1 < argc) {
            port = parsePort(argv[++i]);
            continue;
        }
        if (option == "--bind_ip" && i + 1 < argc) {
            bindIp = argv[++i];
            continue;
        }
        uasserted(ErrorCodes::BadValue, "unrecognised option: " + option);
    }

    ServiceContext service(std::make_unique<EphemeralKVEngine>());
    TransportServer server(&service, bindIp, port, true);
    server.start();
    gServiceForSignals = &service;
    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);
    std::cerr << versionString() << '\n'
              << "storage engine: ephemeral (data is lost on exit)\n"
              << "Waiting for connections on " << bindIp << ":" << server.port() << std::endl;

    service.waitForShutdown();
    std::cerr << "shutting down" << std::endl;
    server.shutdown();
    gServiceForSignals = nullptr;
    std::cerr << "now exiting" << std::endl;
    return 0;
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
