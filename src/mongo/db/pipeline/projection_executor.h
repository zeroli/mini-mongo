#pragma once

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "mongo/bson/bsonobj.h"
#include "mongo/db/pipeline/expression.h"

namespace mongo {

// Reshapes documents for $project, $addFields / $set and $unset.
//   inclusion  {name: 1, "a.b": 1, total: {$add: ["$x", "$y"]}}: keep only these (plus _id),
//              computed fields are appended after the kept ones
//   exclusion  {password: 0, "a.b": 0}: drop these, keep everything else
//   addFields  {total: ..., "a.c": 1}: keep everything and set these fields; values are always
//              expressions, so 1 means the number 1
// Paths may be dotted or nested ({a: {b: 1}} is "a.b"); they apply to every element of arrays.
class ProjectionExecutor {
public:
    // Throw a DBException with MongoDB's error code on invalid specs.
    static std::unique_ptr<ProjectionExecutor> parseProject(const BSONObj& spec);
    static std::unique_ptr<ProjectionExecutor> parseAddFields(const BSONObj& spec);
    // "field" or ["a", "b.c"].
    static std::unique_ptr<ProjectionExecutor> parseUnset(const BSONElement& spec);

    BSONObj apply(const BSONObj& doc) const;

private:
    enum class Mode { kInclusion, kExclusion, kAddFields };

    struct Node {
        enum class Kind { kSubtree, kInclude, kExclude, kComputed };
        Kind kind = Kind::kSubtree;
        std::unique_ptr<Expression> expression;
        std::map<std::string, Node, std::less<>> children;
        std::vector<std::string> order;  // Children in spec order.
    };

    explicit ProjectionExecutor(Mode mode) : mode_(mode) {}

    Node& makePath(std::string_view path);
    void parseLevel(const BSONObj& spec, const std::string& prefix, bool isTopLevel);
    void addLeaf(const std::string& path, const BSONElement& value, bool isTopLevel);

    BSONObj applyInclusion(const BSONObj& obj, const Node& node, const BSONObj& root) const;
    BSONObj applyExclusion(const BSONObj& obj, const Node& node) const;
    BSONObj applyAddFields(const BSONObj& obj, const Node& node, const BSONObj& root) const;
    BSONObj applyToArray(const BSONObj& array, const Node& node, const BSONObj& root) const;

    Mode mode_;
    Node root_;
    // In $project: the first inclusion / exclusion seen, to report mixing them.
    std::string firstInclusion_;
    std::string firstExclusion_;
    std::optional<bool> includeId_;
};

} // namespace mongo
