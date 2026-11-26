#pragma once

#include <string_view>

#include "mongo/base/status.h"
#include "mongo/db/namespace_string.h"
#include "mongo/db/operation_context.h"

namespace mongo {

// Creates an empty collection with its own storage table and its _id index. Fails with
// InvalidNamespace for bad names and NamespaceExists if the collection is already there.
Status createCollection(OperationContext* opCtx, const NamespaceString& nss);

// Fails with NamespaceNotFound if the collection does not exist.
Status dropCollection(OperationContext* opCtx, const NamespaceString& nss);

// Drops every collection of `db`. A database exists only while it has collections, so this
// also removes the database.
Status dropDatabase(OperationContext* opCtx, std::string_view db);

} // namespace mongo
