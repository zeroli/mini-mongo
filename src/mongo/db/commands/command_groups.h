#pragma once

namespace mongo {

class CommandRegistry;

// Each file under db/commands/ registers its commands through one of these. MongoDB registers
// commands from static constructors; in a static library those object files would be dropped by
// the linker because nothing references them, so mini-mongo calls them explicitly.
void registerGenericCommands(CommandRegistry& registry);
void registerQueryCommands(CommandRegistry& registry);
void registerWriteCommands(CommandRegistry& registry);
void registerAggregateCommands(CommandRegistry& registry);
void registerDatabaseCommands(CommandRegistry& registry);
void registerIndexCommands(CommandRegistry& registry);

} // namespace mongo
