// Entry point of the mini-mongo server. MongoDB's equivalent is src/mongo/db/mongod_main.cpp.

#include <chrono>
#include <csignal>
#include <iostream>
#include <memory>
#include <string>

#include "mongo/client/dbclient_connection.h"
#include "mongo/db/repl/background_sync.h"
#include "mongo/db/repl/replication_coordinator.h"
#include "mongo/db/service_context.h"
#include "mongo/db/storage/durable/durable_kv_engine.h"
#include "mongo/db/storage/ephemeral/ephemeral_kv_engine.h"
#include "mongo/db/storage/storage_background_tasks.h"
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
                 "  --dbpath <dir>    directory for data files (default data/db; must exist)\n"
                 "  --storageEngine <name>\n"
                 "                    durable (default) or ephemeral (in memory, lost on exit)\n"
                 "  --syncdelay <s>   seconds between checkpoints (default 60)\n"
                 "  --journalCommitInterval <ms>\n"
                 "                    milliseconds between journal syncs (default 100)\n"
                 "  --replSet <name>  member of replica set <name>: primary, unless --syncFrom\n"
                 "  --syncFrom <host:port>\n"
                 "                    run as a secondary replicating from this member\n"
                 "  --help            show this usage information\n"
                 "  --version         show version information\n";
}

int parseInt(const std::string& option, const std::string& text, int min, int max) {
    int value = 0;
    try {
        value = std::stoi(text);
    } catch (const std::logic_error&) {
        uasserted(ErrorCodes::BadValue, "invalid value for " + option + ": " + text);
    }
    uassert(ErrorCodes::BadValue,
            option + " must be between " + std::to_string(min) + " and " + std::to_string(max) + ": " + text,
            value >= min && value <= max);
    return value;
}

// "host:port" -> {host, port}.
std::pair<std::string, int> parseHostAndPort(const std::string& text) {
    const auto colon = text.rfind(':');
    uassert(ErrorCodes::BadValue, "expected host:port, got " + text, colon != std::string::npos && colon > 0);
    return {text.substr(0, colon), parseInt("--syncFrom", text.substr(colon + 1), 1, 65535)};
}

std::unique_ptr<KVEngine> openStorageEngine(const std::string& name, const std::string& dbpath) {
    if (name == "ephemeral") {
        std::cerr << "storage engine: ephemeral (data is lost on exit)" << std::endl;
        return std::make_unique<EphemeralKVEngine>();
    }
    uassert(ErrorCodes::BadValue, "unknown storage engine: " + name, name == "durable");
    auto engine = std::make_unique<DurableKVEngine>(dbpath);
    const DurableKVEngine::RecoveryStats& stats = engine->recoveryStats();
    std::cerr << "storage engine: durable, dbpath " << dbpath << '\n'
              << "recovery: " << (stats.fromCheckpoint ? "loaded checkpoint at lsn " + std::to_string(stats.checkpointLsn)
                                                       : std::string("no checkpoint"))
              << ", replayed " << stats.entriesApplied << " journal entries";
    if (stats.entriesSkipped > 0) {
        std::cerr << ", skipped " << stats.entriesSkipped << " already in the checkpoint";
    }
    if (stats.tornBytes > 0) {
        std::cerr << ", discarded " << stats.tornBytes << " torn bytes";
    }
    std::cerr << std::endl;
    return engine;
}

int mongodMain(int argc, char* argv[]) {
    int port = 27017;
    std::string bindIp = "127.0.0.1";
    std::string dbpath = "data/db";
    std::string storageEngine = "durable";
    int syncDelaySeconds = 60;
    int journalCommitIntervalMillis = 100;
    std::string replSet;
    std::string syncFrom;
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
            port = parseInt(option, argv[++i], 0, 65535);
            continue;
        }
        if (option == "--bind_ip" && i + 1 < argc) {
            bindIp = argv[++i];
            continue;
        }
        if (option == "--dbpath" && i + 1 < argc) {
            dbpath = argv[++i];
            continue;
        }
        if (option == "--storageEngine" && i + 1 < argc) {
            storageEngine = argv[++i];
            continue;
        }
        if (option == "--syncdelay" && i + 1 < argc) {
            syncDelaySeconds = parseInt(option, argv[++i], 1, 9'999'999);
            continue;
        }
        if (option == "--replSet" && i + 1 < argc) {
            replSet = argv[++i];
            continue;
        }
        if (option == "--syncFrom" && i + 1 < argc) {
            syncFrom = argv[++i];
            continue;
        }
        if (option == "--journalCommitInterval" && i + 1 < argc) {
            journalCommitIntervalMillis = parseInt(option, argv[++i], 1, 500);
            continue;
        }
        uasserted(ErrorCodes::BadValue, "unrecognised option: " + option);
    }

    std::cerr << versionString() << std::endl;
    ServiceContext service(openStorageEngine(storageEngine, dbpath));
    uassert(ErrorCodes::BadValue, "--syncFrom requires --replSet", syncFrom.empty() || !replSet.empty());
    std::unique_ptr<repl::BackgroundSync> backgroundSync;
    if (!replSet.empty()) {
        const auto state = syncFrom.empty() ? repl::ReplicationCoordinator::MemberState::kPrimary
                                            : repl::ReplicationCoordinator::MemberState::kSecondary;
        auto opCtx = service.makeOperationContext();
        service.getReplicationCoordinator()->startReplication(opCtx.get(), replSet, state, syncFrom);
        std::cerr << "replica set " << replSet << ": "
                  << (syncFrom.empty() ? std::string("PRIMARY") : "SECONDARY, syncing from " + syncFrom) << std::endl;
        if (!syncFrom.empty()) {
            const auto [host, sourcePort] = parseHostAndPort(syncFrom);
            backgroundSync = std::make_unique<repl::BackgroundSync>(
                &service,
                [host = host, sourcePort = sourcePort]() -> std::unique_ptr<DBClientBase> {
                    return DBClientConnection::connect(host, sourcePort, "mini-mongo replication");
                },
                std::chrono::milliseconds(100));
            backgroundSync->start();
        }
    }
    StorageBackgroundTasks storageTasks(&service, std::chrono::milliseconds(journalCommitIntervalMillis),
                                        std::chrono::seconds(syncDelaySeconds));
    TransportServer server(&service, bindIp, port, true);
    server.start();
    gServiceForSignals = &service;
    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);
    std::cerr << "Waiting for connections on " << bindIp << ":" << server.port() << std::endl;

    service.waitForShutdown();
    std::cerr << "shutting down" << std::endl;
    if (backgroundSync) {
        backgroundSync->shutdown();
    }
    server.shutdown();
    storageTasks.shutdown();
    // A clean shutdown leaves an empty journal, so the next start has nothing to replay.
    service.checkpoint();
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
