#include "mongo/db/pipeline/pipeline.h"

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/db_raii.h"
#include "mongo/db/query/canonical_query.h"
#include "mongo/db/query/get_executor.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

template <class T>
T* stageAs(const std::unique_ptr<DocumentSource>& stage) {
    return dynamic_cast<T*>(stage.get());
}

// Applies the first rewrite that fits at position `i`; returns whether anything changed.
bool optimizeAt(std::vector<std::unique_ptr<DocumentSource>>& stages, std::size_t i) {
    auto& current = stages[i];
    auto& next = stages[i + 1];
    if (auto* first = stageAs<DocumentSourceMatch>(current)) {
        if (auto* second = stageAs<DocumentSourceMatch>(next)) {
            BSONObjBuilder combined;
            BSONArrayBuilder conjuncts(combined.subarrayStart("$and"));
            conjuncts.append(first->getQuery());
            conjuncts.append(second->getQuery());
            conjuncts.done();
            current = std::make_unique<DocumentSourceMatch>(combined.obj());
            stages.erase(stages.begin() + static_cast<std::ptrdiff_t>(i) + 1);
            return true;
        }
    }
    if (auto* sort = stageAs<DocumentSourceSort>(current)) {
        // With a limit, the sort decides which documents survive, so filtering must stay after it.
        if (stageAs<DocumentSourceMatch>(next) && !sort->limit()) {
            std::swap(current, next);
            return true;
        }
        if (auto* limit = stageAs<DocumentSourceLimit>(next)) {
            sort->setLimit(limit->limit());
            stages.erase(stages.begin() + static_cast<std::ptrdiff_t>(i) + 1);
            return true;
        }
    }
    if (auto* skip = stageAs<DocumentSourceSkip>(current)) {
        if (auto* limit = stageAs<DocumentSourceLimit>(next)) {
            const long long skipped = skip->skip();
            current = std::make_unique<DocumentSourceLimit>(skipped + limit->limit());
            next = std::make_unique<DocumentSourceSkip>(skipped);
            return true;
        }
        if (auto* secondSkip = stageAs<DocumentSourceSkip>(next)) {
            current = std::make_unique<DocumentSourceSkip>(skip->skip() + secondSkip->skip());
            stages.erase(stages.begin() + static_cast<std::ptrdiff_t>(i) + 1);
            return true;
        }
    }
    if (auto* limit = stageAs<DocumentSourceLimit>(current)) {
        if (auto* secondLimit = stageAs<DocumentSourceLimit>(next)) {
            current = std::make_unique<DocumentSourceLimit>(std::min(limit->limit(), secondLimit->limit()));
            stages.erase(stages.begin() + static_cast<std::ptrdiff_t>(i) + 1);
            return true;
        }
    }
    return false;
}

} // namespace

std::unique_ptr<Pipeline> Pipeline::parse(const BSONObj& stages) {
    auto pipeline = std::make_unique<Pipeline>();
    for (const BSONElement& stage : stages) {
        uassert(ErrorCodes::TypeMismatch, "Each element of the 'pipeline' array must be an object",
                stage.type() == Object);
        for (auto& parsed : DocumentSource::parse(stage.embeddedObject())) {
            pipeline->stages_.push_back(std::move(parsed));
        }
    }
    return pipeline;
}

void Pipeline::optimize() {
    bool changed = true;
    while (changed) {
        changed = false;
        for (std::size_t i = 0; i + 1 < stages_.size() && !changed; ++i) {
            changed = optimizeAt(stages_, i);
        }
    }
}

void Pipeline::attachCursor(OperationContext* opCtx, const Collection* collection, const NamespaceString& nss) {
    FindCommandRequest request;
    request.nss = nss;
    if (!stages_.empty()) {
        if (auto* match = stageAs<DocumentSourceMatch>(stages_.front())) {
            request.filter = match->getQuery();
            stages_.erase(stages_.begin());
        }
    }
    if (!stages_.empty()) {
        if (auto* sort = stageAs<DocumentSourceSort>(stages_.front())) {
            request.sort = sort->pattern().spec();
            request.limit = sort->limit();
            stages_.erase(stages_.begin());
        } else if (auto* limit = stageAs<DocumentSourceLimit>(stages_.front())) {
            request.limit = limit->limit();
            stages_.erase(stages_.begin());
        }
    }
    auto query = uassertStatusOK(CanonicalQuery::canonicalize(std::move(request)));
    stages_.insert(stages_.begin(),
                   std::make_unique<DocumentSourceCursor>(getExecutorFind(opCtx, collection, std::move(query))));
    stitch();
}

void Pipeline::stitch() {
    for (std::size_t i = 1; i < stages_.size(); ++i) {
        stages_[i]->setSource(stages_[i - 1].get());
    }
}

std::optional<BSONObj> Pipeline::getNext() {
    invariant(!stages_.empty());
    return stages_.back()->getNext();
}

BSONObj Pipeline::serialize() const {
    BSONArrayBuilder stages;
    for (const auto& stage : stages_) {
        stages.append(stage->serialize());
    }
    return stages.arr();
}

namespace {

std::unique_ptr<Pipeline> preparePipeline(OperationContext* opCtx,
                                          const Collection* collection,
                                          const NamespaceString& nss,
                                          const BSONElement& stages) {
    uassert(ErrorCodes::TypeMismatch, "'pipeline' option must be specified as an array", stages.type() == Array);
    auto pipeline = Pipeline::parse(stages.embeddedObject());
    pipeline->optimize();
    pipeline->attachCursor(opCtx, collection, nss);
    return pipeline;
}

} // namespace

StatusWith<std::vector<BSONObj>> runAggregate(OperationContext* opCtx,
                                              const NamespaceString& nss,
                                              const BSONElement& stages) {
    try {
        // Held until every result is computed; the $cursor stage yields it now and then.
        AutoGetCollection autoCollection(opCtx, nss, MODE_IS);
        auto pipeline = preparePipeline(opCtx, autoCollection.getCollection(), nss, stages);
        std::vector<BSONObj> results;
        while (auto doc = pipeline->getNext()) {
            results.push_back(std::move(*doc));
        }
        return results;
    } catch (const DBException& exception) {
        return exception.toStatus();
    }
}

StatusWith<BSONObj> explainAggregate(OperationContext* opCtx, const NamespaceString& nss, const BSONElement& stages) {
    try {
        AutoGetCollection autoCollection(opCtx, nss, MODE_IS);
        auto pipeline = preparePipeline(opCtx, autoCollection.getCollection(), nss, stages);
        // Running the pipeline lets the query planner pick its winning plan.
        while (pipeline->getNext()) {
        }
        BSONObjBuilder builder;
        builder.appendArray("stages", pipeline->serialize());
        builder.append("ok", 1);
        return builder.obj();
    } catch (const DBException& exception) {
        return exception.toStatus();
    }
}

} // namespace mongo
