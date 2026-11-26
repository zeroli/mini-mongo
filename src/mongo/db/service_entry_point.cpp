#include "mongo/db/service_entry_point.h"

#include <exception>

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/commands.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

BSONObj errorReply(const Status& status) {
    BSONObjBuilder reply;
    reply.append("ok", 0.0);
    reply.append("errmsg", status.reason());
    reply.append("code", static_cast<int>(status.code()));
    reply.append("codeName", status.codeString());
    return reply.obj();
}

} // namespace

BSONObj ServiceEntryPoint::handleRequest(const OpMsgRequest& request) {
    std::lock_guard<std::mutex> globalLock(service_->getGlobalMutex());
    try {
        const std::string db = request.getDatabase();
        uassert(ErrorCodes::InvalidNamespace, "Invalid database name: '" + db + "'", NamespaceString::validDBName(db));
        const std::string_view name = request.getCommandName();
        Command* command = globalCommandRegistry().findCommand(name);
        uassert(ErrorCodes::CommandNotFound, "no such command: '" + std::string(name) + "'", command);
        uassert(ErrorCodes::Unauthorized,
                command->getName() + " may only be run against the admin database.",
                !command->adminOnly() || db == "admin");

        auto opCtx = service_->makeOperationContext();
        BSONObjBuilder reply;
        command->run(opCtx.get(), request, reply);
        reply.append("ok", 1.0);
        return reply.obj();
    } catch (const DBException& exception) {
        return errorReply(exception.toStatus());
    } catch (const std::exception& exception) {
        return errorReply(Status(ErrorCodes::InternalError, exception.what()));
    }
}

} // namespace mongo
