#pragma once

#include <map>
#include <memory>
#include <string>
#include <string_view>

#include "mongo/base/status.h"
#include "mongo/bson/bsonobj.h"
#include "mongo/db/field_ref.h"
#include "mongo/util/time_support.h"

namespace mongo {

// Everything a modifier may need besides the value it modifies.
struct ApplyContext {
    // The document before the update; $rename reads its source from here.
    const BSONObj& originalDoc;
    // The array index matched by the query, which replaces the positional "$" ("" if none).
    std::string_view matchedField;
    // True when the update builds the document for an upsert; enables $setOnInsert.
    bool isInsert = false;
    Date_t now;
};

// What a modifier decided for one field.
struct ModifyResult {
    enum Kind { kNoop, kSet, kRemove };

    Kind kind = kNoop;
    BSONObj value;  // {"": newValue} when kind is kSet.

    static ModifyResult noop() {
        return ModifyResult();
    }
    static ModifyResult remove() {
        return ModifyResult{kRemove, BSONObj()};
    }
    // `holder` has the new value as its only element.
    static ModifyResult set(BSONObj holder) {
        return ModifyResult{kSet, std::move(holder)};
    }
};

// One update operator applied at one path, e.g. the {$inc: {"stats.views": 1}} part.
class ModifierNode {
public:
    virtual ~ModifierNode() = default;

    // `existing` is the current value (EOO if the field is missing); `path` is the resolved
    // dotted path for error messages; `insideArray` is true if the target is an array element.
    // Throws AssertionException for type errors and the like.
    virtual ModifyResult apply(const BSONElement& existing,
                               const ApplyContext& context,
                               const std::string& path,
                               bool insideArray) const = 0;

    // Whether a missing target field gets created, along with missing parent objects.
    virtual bool createsMissingField(const ApplyContext& context) const = 0;
};

// The parsed update as a tree of path components: {$set: {"a.b": 1}, $inc: {"a.c": 1, d: 1}}
// becomes a -> {b: $set, c: $inc}, d -> $inc. Children are kept sorted, which is the order in
// which newly created fields are appended (as in MongoDB). Keys "$" and "$[]" are the positional
// and all-elements operators.
class UpdateTreeNode {
public:
    // Adds a modifier at `path`. Fails with ConflictingUpdateOperators if `path` equals, contains or
    // is contained in a path already in the tree.
    Status addModifier(const FieldRef& path, std::unique_ptr<ModifierNode> modifier);

    bool isLeaf() const {
        return modifier_ != nullptr;
    }

    bool createsMissingField(const ApplyContext& context) const;

    // Returns the updated document. Throws AssertionException on errors.
    BSONObj apply(const BSONObj& doc, const ApplyContext& context) const;

private:
    friend class UpdateApplier;

    std::unique_ptr<ModifierNode> modifier_;
    std::map<std::string, std::unique_ptr<UpdateTreeNode>, std::less<>> children_;
};

} // namespace mongo
