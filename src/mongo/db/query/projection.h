#pragma once

#include <map>
#include <string>

#include "mongo/base/status_with.h"
#include "mongo/bson/bsonobj.h"

namespace mongo {

// A parsed find() projection: either inclusion ({name: 1, "address.city": 1}) or exclusion
// ({password: 0}). _id is included unless {_id: 0}, and may be excluded in either kind.
// Computed fields, literals and the $slice / $elemMatch / positional operators are not supported.
class Projection {
public:
    enum class Type { kInclusion, kExclusion };

    static StatusWith<Projection> parse(const BSONObj& spec);

    Type type() const {
        return type_;
    }

    // Builds the projected document. Field order follows the input document, not the spec.
    BSONObj apply(const BSONObj& doc) const;

private:
    // The spec as a tree of path parts: {"a.b": 1, "a.c": 1, d: 1} is a -> {b, c}, d.
    struct Node {
        std::map<std::string, Node, std::less<>> children;
        bool isLeaf = false;
    };

    Status addPath(std::string_view path);
    BSONObj applyToObject(const BSONObj& obj, const Node& node, bool isTopLevel) const;
    BSONObj applyToArray(const BSONObj& array, const Node& node) const;

    Node root_;
    Type type_ = Type::kExclusion;
    bool includeId_ = true;
};

} // namespace mongo
