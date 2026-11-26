#include "mongo/db/commands.h"

#include <algorithm>

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/commands/command_groups.h"
#include "mongo/db/repl/replication_coordinator.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

class FunctionCommand : public Command {
public:
    FunctionCommand(std::string name, std::string help, CommandRegistry::RunFunction run, bool adminOnly)
        : Command(std::move(name), std::move(help)), run_(std::move(run)), adminOnly_(adminOnly) {}

    bool adminOnly() const override {
        return adminOnly_;
    }

    void run(OperationContext* opCtx, const OpMsgRequest& request, BSONObjBuilder& result) override {
        run_(opCtx, request, result);
    }

private:
    CommandRegistry::RunFunction run_;
    bool adminOnly_;
};

} // namespace

void CommandRegistry::registerCommand(std::unique_ptr<Command> command, const std::vector<std::string>& aliases) {
    Command* raw = command.get();
    invariant(byName_.emplace(raw->getName(), raw).second);
    for (const std::string& alias : aliases) {
        invariant(byName_.emplace(alias, raw).second);
    }
    commands_.push_back(std::move(command));
}

void CommandRegistry::add(std::string name,
                          std::string help,
                          RunFunction run,
                          const std::vector<std::string>& aliases,
                          bool adminOnly) {
    registerCommand(std::make_unique<FunctionCommand>(std::move(name), std::move(help), std::move(run), adminOnly),
                    aliases);
}

Command* CommandRegistry::findCommand(std::string_view name) const {
    const auto it = byName_.find(name);
    return it == byName_.end() ? nullptr : it->second;
}

std::vector<const Command*> CommandRegistry::allCommands() const {
    std::vector<const Command*> all;
    for (const auto& command : commands_) {
        all.push_back(command.get());
    }
    std::sort(all.begin(), all.end(), [](const Command* left, const Command* right) {
        return left->getName() < right->getName();
    });
    return all;
}

CommandRegistry& globalCommandRegistry() {
    static CommandRegistry registry = [] {
        CommandRegistry created;
        registerGenericCommands(created);
        registerQueryCommands(created);
        registerWriteCommands(created);
        registerAggregateCommands(created);
        registerDatabaseCommands(created);
        registerIndexCommands(created);
        return created;
    }();
    return registry;
}

namespace command_helpers {

NamespaceString parseNsCollectionRequired(const std::string& db, const BSONObj& body) {
    const BSONElement first = body.firstElement();
    uassert(ErrorCodes::InvalidNamespace,
            std::string("collection name has invalid type ") + typeName(first.type()),
            first.type() == String);
    const NamespaceString nss(db, first.valueStringData());
    uassert(ErrorCodes::InvalidNamespace, "Invalid namespace specified '" + nss.ns() + "'", nss.isValid());
    return nss;
}

void appendCursorResponse(BSONObjBuilder& result,
                          long long cursorId,
                          std::string_view ns,
                          const std::vector<BSONObj>& batch,
                          bool isFirstBatch) {
    BSONObjBuilder cursor(result.subobjStart("cursor"));
    BSONArrayBuilder batchBuilder(cursor.subarrayStart(isFirstBatch ? "firstBatch" : "nextBatch"));
    for (const BSONObj& doc : batch) {
        batchBuilder.append(doc);
    }
    batchBuilder.done();
    cursor.append("id", cursorId);
    cursor.append("ns", ns);
    cursor.done();
}

void checkCanWrite(OperationContext* opCtx, const NamespaceString& nss) {
    repl::ReplicationCoordinator::get(opCtx)->checkCanAcceptWritesFor(nss);
}

void checkKnownFields(std::string_view structName, const BSONObj& body, const std::vector<std::string_view>& allowed) {
    bool first = true;
    for (const BSONElement& element : body) {
        const std::string_view name = element.fieldNameStringData();
        // The command name itself and the generic arguments every command accepts.
        if (first || name == "$db" || name == "lsid" || name == "comment" || name == "writeConcern" ||
            name == "readConcern" || name == "$readPreference" || name == "apiVersion") {
            first = false;
            continue;
        }
        uassert(40415,
                "BSON field '" + std::string(structName) + "." + std::string(name) + "' is an unknown field.",
                std::find(allowed.begin(), allowed.end(), name) != allowed.end());
    }
}

} // namespace command_helpers
} // namespace mongo
