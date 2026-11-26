#pragma once

#include <memory>
#include <optional>
#include <vector>

#include "mongo/base/status_with.h"
#include "mongo/bson/bsonobj.h"
#include "mongo/db/catalog/collection.h"
#include "mongo/db/pipeline/document_source.h"

namespace mongo {

// A parsed aggregation pipeline: [{$match: ...}, {$group: ...}, ...].
class Pipeline {
public:
    // `stages` is the pipeline array. Throws on invalid stages.
    static std::unique_ptr<Pipeline> parse(const BSONObj& stages);

    // Rewrites the pipeline without changing its result, as MongoDB's Pipeline::optimizePipeline:
    //   $match, $match         -> one $match with $and
    //   $sort, $match          -> $match, $sort        (filter first, sort less)
    //   $skip n, $limit m      -> $limit n+m, $skip n  (lets the limit reach a $sort)
    //   $sort, $limit m        -> $sort keeping the top m
    //   $limit a, $limit b     -> $limit min(a, b);    $skip a, $skip b -> $skip a+b
    void optimize();

    // Turns a leading $match, $sort and/or $limit into a find on the collection, so they can
    // use indexes, and puts a $cursor stage first. `collection` may be null.
    void attachCursor(OperationContext* opCtx, const Collection* collection, const NamespaceString& nss);

    // The next result; attachCursor() must have been called.
    std::optional<BSONObj> getNext();

    // The stages as explain shows them: [{$cursor: {queryPlanner: ...}}, {$group: ...}].
    BSONObj serialize() const;

private:
    void stitch();

    std::vector<std::unique_ptr<DocumentSource>> stages_;
};

// The aggregate command. Returns every result; MongoDB returns a cursor like find does.
StatusWith<std::vector<BSONObj>> runAggregate(OperationContext* opCtx,
                                              const NamespaceString& nss,
                                              const BSONElement& pipeline);

// aggregate with {explain: true}: runs the pipeline and returns {stages: [...]}.
StatusWith<BSONObj> explainAggregate(OperationContext* opCtx, const NamespaceString& nss, const BSONElement& pipeline);

} // namespace mongo
