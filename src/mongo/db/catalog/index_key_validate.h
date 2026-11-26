#pragma once

#include "mongo/base/status_with.h"
#include "mongo/bson/bsonobj.h"

namespace mongo {
namespace index_key_validate {

// Checks a key pattern such as {a: 1, "b.c": -1}: at least one field, no empty or duplicate field
// names, and every value a non-zero number. Strings name special index types ("hashed", "text",
// "2dsphere"), which mini-mongo does not implement.
Status validateKeyPattern(const BSONObj& key);

// Validates a createIndexes spec {key: {...}, name: "...", unique: true, sparse: true, v: 2} and
// returns it normalized: fields in the order v, key, name, unique, sparse; false options dropped.
StatusWith<BSONObj> validateIndexSpec(const BSONObj& spec);

} // namespace index_key_validate
} // namespace mongo
