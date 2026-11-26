#pragma once

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "mongo/bson/bsonobj.h"
#include "mongo/db/namespace_string.h"
#include "mongo/db/operation_context.h"
#include "mongo/rpc/op_msg.h"

namespace mongo {

class BSONObjBuilder;

// A database command such as find or insert: a BSON request in, a BSON reply out.
class Command {
public:
    Command(std::string name, std::string help) : name_(std::move(name)), help_(std::move(help)) {}
    virtual ~Command() = default;

    const std::string& getName() const {
        return name_;
    }

    const std::string& help() const {
        return help_;
    }

    // Commands such as listDatabases that only run against the "admin" database.
    virtual bool adminOnly() const {
        return false;
    }

    // Appends the reply fields, except "ok", to `result`. Errors are thrown as DBExceptions; the
    // ServiceEntryPoint turns them into {ok: 0, errmsg, code, codeName}.
    virtual void run(OperationContext* opCtx, const OpMsgRequest& request, BSONObjBuilder& result) = 0;

private:
    std::string name_;
    std::string help_;
};

// All commands by name (and alias), like MongoDB's global CommandRegistry.
class CommandRegistry {
public:
    using RunFunction = std::function<void(OperationContext*, const OpMsgRequest&, BSONObjBuilder&)>;

    void registerCommand(std::unique_ptr<Command> command, const std::vector<std::string>& aliases = {});

    // Shorthand for a command whose whole implementation is `run`.
    void add(std::string name, std::string help, RunFunction run, const std::vector<std::string>& aliases = {},
             bool adminOnly = false);

    // nullptr if unknown.
    Command* findCommand(std::string_view name) const;

    // Each command once, sorted by name.
    std::vector<const Command*> allCommands() const;

private:
    std::vector<std::unique_ptr<Command>> commands_;
    std::map<std::string, Command*, std::less<>> byName_;
};

// The registry with every built-in command.
CommandRegistry& globalCommandRegistry();

// Helpers shared by the command implementations.
namespace command_helpers {

// The collection named by the first field, e.g. {insert: "users"} in database `db`.
NamespaceString parseNsCollectionRequired(const std::string& db, const BSONObj& body);

// Appends {cursor: {firstBatch|nextBatch: [...], id, ns}}.
void appendCursorResponse(BSONObjBuilder& result,
                          long long cursorId,
                          std::string_view ns,
                          const std::vector<BSONObj>& batch,
                          bool isFirstBatch);

// Throws unless this server may accept writes to `nss`: NotWritablePrimary on a secondary.
void checkCanWrite(OperationContext* opCtx, const NamespaceString& nss);

// Throws 40415 unless every field of `body` is in `allowed` (generic fields like $db are always
// allowed).
void checkKnownFields(std::string_view structName, const BSONObj& body, const std::vector<std::string_view>& allowed);

} // namespace command_helpers
} // namespace mongo
