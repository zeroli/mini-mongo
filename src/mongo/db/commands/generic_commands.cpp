#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/commands.h"
#include "mongo/db/commands/command_groups.h"
#include "mongo/db/service_context.h"
#include "mongo/util/time_support.h"
#include "mongo/util/version.h"

namespace mongo {

void registerGenericCommands(CommandRegistry& registry) {
    registry.add("ping", "a way to check that the server is alive", [](OperationContext*, const OpMsgRequest&, BSONObjBuilder&) {});

    // The handshake drivers send first; Step 14 makes it travel over the network.
    registry.add(
        "hello",
        "describes the server: role, limits and wire protocol versions",
        [](OperationContext* opCtx, const OpMsgRequest&, BSONObjBuilder& result) {
            opCtx->getServiceContext()->getReplicationCoordinator()->appendHelloFields(result);
            result.append("maxBsonObjectSize", kBSONObjMaxUserSize);
            result.append("maxMessageSizeBytes", 48'000'000);
            result.append("maxWriteBatchSize", 100'000);
            result.append("localTime", Date_t::now());
            result.append("minWireVersion", 0);
            result.append("maxWireVersion", 17);
            result.append("readOnly", false);
        },
        {"isMaster", "ismaster"});

    registry.add("buildInfo", "the server version", [](OperationContext*, const OpMsgRequest&, BSONObjBuilder& result) {
        result.append("version", kMiniMongoVersion);
        result.append("gitVersion", "mini-mongo step " + std::to_string(kCurrentStep));
        result.append("bits", 64);
        result.append("maxBsonObjectSize", kBSONObjMaxUserSize);
    }, {"buildinfo"});

    registry.add("listCommands", "every command with its help text", [](OperationContext*, const OpMsgRequest&, BSONObjBuilder& result) {
        BSONObjBuilder commands(result.subobjStart("commands"));
        for (const Command* command : globalCommandRegistry().allCommands()) {
            BSONObjBuilder info(commands.subobjStart(command->getName()));
            info.append("help", command->help());
            info.append("adminOnly", command->adminOnly());
            info.done();
        }
        commands.done();
    });

    // MongoDB closes the connection without replying; mini-mongo replies first, then stops.
    registry.add(
        "shutdown",
        "stop the server",
        [](OperationContext* opCtx, const OpMsgRequest&, BSONObjBuilder&) {
            opCtx->getServiceContext()->requestShutdown();
        },
        {},
        true);

    registry.add(
        "replSetGetStatus",
        "the replication state of this member",
        [](OperationContext* opCtx, const OpMsgRequest&, BSONObjBuilder& result) {
            opCtx->getServiceContext()->getReplicationCoordinator()->appendStatus(result);
        },
        {},
        true);

    // Forces everything to disk: a checkpoint, after which recovery needs no journal.
    registry.add(
        "fsync",
        "write all data to disk",
        [](OperationContext* opCtx, const OpMsgRequest&, BSONObjBuilder& result) {
            ServiceContext* service = opCtx->getServiceContext();
            service->getStorageEngine()->flushJournal();
            service->checkpoint();
            result.append("numFiles", 1);
        },
        {},
        true);

    // {lockInfo: [{resourceId: "{Collection: test.c}", granted: [{mode, lockerId}], pending: [...]}]}
    registry.add(
        "lockInfo",
        "every lock that is held or waited for",
        [](OperationContext* opCtx, const OpMsgRequest&, BSONObjBuilder& result) {
            const auto appendRequests = [](BSONObjBuilder& builder, const char* name,
                                           const std::vector<LockManager::RequestInfo>& requests) {
                BSONArrayBuilder array(builder.subarrayStart(name));
                for (const LockManager::RequestInfo& request : requests) {
                    array.append(BSON("mode" << modeName(request.mode) << "lockerId"
                                             << static_cast<long long>(request.locker)));
                }
            };
            BSONArrayBuilder resources(result.subarrayStart("lockInfo"));
            for (const auto& info : opCtx->getServiceContext()->getLockManager()->getLockInfo()) {
                BSONObjBuilder resource(resources.subobjStart());
                resource.append("resourceId", info.resource.toString());
                appendRequests(resource, "granted", info.granted);
                appendRequests(resource, "pending", info.pending);
            }
        },
        {},
        true);
}

} // namespace mongo
