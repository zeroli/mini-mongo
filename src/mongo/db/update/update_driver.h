#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "mongo/base/status_with.h"
#include "mongo/bson/bsonobj.h"
#include "mongo/db/matcher/expression.h"
#include "mongo/db/update/update_node.h"

namespace mongo {

// A parsed update: either a replacement document ({name: "x", qty: 1}) or modifiers
// ({$set: {...}, $inc: {...}}). Supported modifiers: $set $unset $inc $mul $min $max $rename
// $currentDate $setOnInsert $push $addToSet $pull $pullAll $pop, with the positional "$" and
// all-elements "$[]" path components.
class UpdateDriver {
public:
    static StatusWith<std::unique_ptr<UpdateDriver>> parse(const BSONObj& update);

    bool isReplacement() const {
        return isReplacement_;
    }

    // Whether the update uses "$" and therefore needs the matched array index from the query.
    bool needsMatchDetails() const {
        return hasPositional_;
    }

    // Returns the new version of `doc`. `matchedField` is the array index matched by the query
    // (see MatchDetails); `isInsert` is true when building an upsert document.
    StatusWith<BSONObj> apply(const BSONObj& doc, std::string_view matchedField, bool isInsert) const;

    // The document an upsert inserts when nothing matched: the query's equality conditions
    // ({a: 1, "b.c": 2} gives {a: 1, b: {c: 2}}), then the update applied with isInsert = true.
    StatusWith<BSONObj> makeUpsertDocument(const MatchExpression& query) const;

private:
    // Throws if a $rename source or destination path runs through an array in `doc`.
    void checkRenamePaths(const BSONObj& doc) const;

    bool isReplacement_ = false;
    bool hasPositional_ = false;
    BSONObj replacement_;
    UpdateTreeNode root_;
    std::vector<std::string> renameSources_;
    std::vector<std::string> renameDestinations_;
};

} // namespace mongo
