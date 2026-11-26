#pragma once

#include <string>
#include <vector>

#include "mongo/bson/bsonobj.h"
#include "mongo/db/bson/dotted_path_support.h"

namespace mongo {

// For each field of a key pattern, the path components at which documents traversed an array.
// {a.b: 1} on {a: [{b: 1}]} gives [{0}]: the index is "multikey" on "a". The query planner
// (Step 11) needs this to know which bounds it may intersect.
using MultikeyPaths = std::vector<MultikeyComponents>;

// Computes the index keys of a document for a key pattern like {a: 1, "b.c": -1}, following
// src/mongo/db/index/btree_key_generator.cpp:
//   - A missing field gives null: {a: 1} indexes {} as {"": null}.
//   - An array gives one key per element, so {a: [1, 2]} has keys 1 and 2 ("multikey").
//     An empty array gives undefined, and nested arrays are indexed as whole values.
//   - At most one array may be expanded per key: {a: 1, b: 1} on {a: [1], b: [2]} fails with
//     CannotIndexParallelArrays. Fields under one shared array expand together, so
//     {"a.b": 1, "a.c": 1} on {a: [{b: 1, c: 2}, {b: 3, c: 4}]} gives (1, 2) and (3, 4).
// Keys are BSON objects with empty field names, e.g. {"": 1, "": "x"}. Numeric path components
// ("a.0") are treated as plain field names; MongoDB's positional indexing is not supported.
class BtreeKeyGenerator {
public:
    BtreeKeyGenerator(std::vector<std::string> fieldNames, bool isSparse);

    // Appends the keys of `doc` (possibly with duplicates) to `keys`. A sparse index produces no
    // key when every indexed field is missing. `multikeyPaths`, if given, must have one entry per
    // field.
    void getKeys(const BSONObj& doc, std::vector<BSONObj>* keys, MultikeyPaths* multikeyPaths) const;

private:
    void getKeysWithArray(std::vector<std::string_view> fieldNames,
                          std::vector<BSONElement> fixed,
                          const BSONObj& obj,
                          std::size_t numNotFound,
                          std::vector<BSONObj>* keys,
                          MultikeyPaths* multikeyPaths) const;

    std::vector<std::string> fieldNames_;
    std::vector<std::size_t> pathLengths_;
    bool isSparse_;
};

} // namespace mongo
