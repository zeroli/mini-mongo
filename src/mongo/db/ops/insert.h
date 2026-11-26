#pragma once

#include "mongo/base/status_with.h"
#include "mongo/bson/bsonobj.h"
#include "mongo/db/namespace_string.h"

namespace mongo {

// Validates a user document before insertion and returns the document to store:
//  - at most 16MB;
//  - at most one _id, which may not be an array, regex or undefined, nor an object with
//    $-prefixed fields;
//  - _id becomes the first field; a missing _id is generated as an ObjectId.
// Returns the input unchanged (sharing its buffer) when nothing needs fixing.
StatusWith<BSONObj> fixDocumentForInsert(const BSONObj& doc);

// Whether users may create (and therefore implicitly insert into) `nss`: a valid name, not a
// reserved system collection, and at most 255 bytes long.
Status userAllowedCreateNS(const NamespaceString& nss);

} // namespace mongo
