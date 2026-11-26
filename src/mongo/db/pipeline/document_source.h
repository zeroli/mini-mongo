#pragma once

#include <algorithm>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "mongo/bson/bsonobj.h"
#include "mongo/db/matcher/expression.h"
#include "mongo/db/pipeline/accumulator.h"
#include "mongo/db/pipeline/expression.h"
#include "mongo/db/pipeline/projection_executor.h"
#include "mongo/db/query/plan_executor.h"
#include "mongo/db/query/sort_pattern.h"

namespace mongo {

// One stage of an aggregation pipeline. Stages pull documents from their source one at a time,
// like PlanStages but without the work()/NEED_TIME protocol: getNext() blocks until it has a
// document or the input is exhausted.
class DocumentSource {
public:
    explicit DocumentSource(const char* name) : name_(name) {}
    virtual ~DocumentSource() = default;

    DocumentSource(const DocumentSource&) = delete;
    DocumentSource& operator=(const DocumentSource&) = delete;

    // "$match", "$group", ...
    const char* name() const {
        return name_;
    }

    void setSource(DocumentSource* source) {
        source_ = source;
    }

    // The next output document, or nullopt at the end.
    virtual std::optional<BSONObj> getNext() = 0;

    // {$match: {...}}, as explain shows the stage.
    virtual BSONObj serialize() const = 0;

    // Parses one stage {$name: spec}. Most stages give one DocumentSource; $count gives two
    // ($group then $project), as in MongoDB. Throws on invalid specs.
    static std::vector<std::unique_ptr<DocumentSource>> parse(const BSONObj& stageSpec);

protected:
    DocumentSource* source_ = nullptr;

private:
    const char* name_;
};

// Feeds the pipeline from a find plan; the pipeline's leading $match/$sort/$limit become its
// filter, sort and limit so that they can use indexes.
class DocumentSourceCursor : public DocumentSource {
public:
    explicit DocumentSourceCursor(std::unique_ptr<PlanExecutor> executor)
        : DocumentSource("$cursor"), executor_(std::move(executor)) {}

    std::optional<BSONObj> getNext() override;
    BSONObj serialize() const override;

private:
    std::unique_ptr<PlanExecutor> executor_;
};

class DocumentSourceMatch : public DocumentSource {
public:
    explicit DocumentSourceMatch(const BSONObj& filter);

    const BSONObj& getQuery() const {
        return filter_;
    }

    std::optional<BSONObj> getNext() override;
    BSONObj serialize() const override;

private:
    BSONObj filter_;
    std::unique_ptr<MatchExpression> expression_;
};

// $project, $addFields, $set and $unset.
class DocumentSourceTransform : public DocumentSource {
public:
    DocumentSourceTransform(const char* name, BSONObj spec, std::unique_ptr<ProjectionExecutor> executor)
        : DocumentSource(name), spec_(std::move(spec)), executor_(std::move(executor)) {}

    std::optional<BSONObj> getNext() override;
    BSONObj serialize() const override;

private:
    BSONObj spec_;
    std::unique_ptr<ProjectionExecutor> executor_;
};

// {$group: {_id: <expression>, <field>: {<accumulator>: <expression>}, ...}}. Consumes all input
// before producing anything; groups come out in the order their first document arrived.
class DocumentSourceGroup : public DocumentSource {
public:
    explicit DocumentSourceGroup(const BSONObj& spec);

    std::optional<BSONObj> getNext() override;
    BSONObj serialize() const override;

private:
    struct AccumulatedField {
        std::string name;
        std::string accumulator;
        std::unique_ptr<Expression> argument;
    };

    struct Group {
        Value key;
        std::vector<std::unique_ptr<Accumulator>> accumulators;
    };

    void consumeInput();

    BSONObj spec_;
    std::unique_ptr<Expression> idExpression_;
    std::vector<AccumulatedField> fields_;
    bool consumed_ = false;
    std::vector<Group> groups_;
    std::size_t nextGroup_ = 0;
};

class DocumentSourceSort : public DocumentSource {
public:
    DocumentSourceSort(SortPattern pattern, std::optional<long long> limit = std::nullopt)
        : DocumentSource("$sort"), pattern_(std::move(pattern)), limit_(limit) {}

    const SortPattern& pattern() const {
        return pattern_;
    }

    const std::optional<long long>& limit() const {
        return limit_;
    }

    // A following $limit folded in: only the first `limit` documents are kept (top-k).
    void setLimit(long long limit) {
        limit_ = limit_ ? std::min(*limit_, limit) : limit;
    }

    std::optional<BSONObj> getNext() override;
    BSONObj serialize() const override;

private:
    SortPattern pattern_;
    std::optional<long long> limit_;
    bool sorted_ = false;
    std::deque<BSONObj> output_;
};

class DocumentSourceLimit : public DocumentSource {
public:
    explicit DocumentSourceLimit(long long limit) : DocumentSource("$limit"), limit_(limit) {}

    long long limit() const {
        return limit_;
    }

    std::optional<BSONObj> getNext() override;
    BSONObj serialize() const override;

private:
    long long limit_;
    long long returned_ = 0;
};

class DocumentSourceSkip : public DocumentSource {
public:
    explicit DocumentSourceSkip(long long skip) : DocumentSource("$skip"), skip_(skip) {}

    long long skip() const {
        return skip_;
    }

    std::optional<BSONObj> getNext() override;
    BSONObj serialize() const override;

private:
    long long skip_;
    long long skipped_ = 0;
};

// {$unwind: "$sizes"} or {$unwind: {path: "$sizes", includeArrayIndex: "i",
// preserveNullAndEmptyArrays: true}}: one output document per array element.
class DocumentSourceUnwind : public DocumentSource {
public:
    DocumentSourceUnwind(std::string path, std::optional<std::string> indexField, bool preserveNullAndEmpty)
        : DocumentSource("$unwind"),
          path_(std::move(path)),
          indexField_(std::move(indexField)),
          preserveNullAndEmpty_(preserveNullAndEmpty) {}

    std::optional<BSONObj> getNext() override;
    BSONObj serialize() const override;

private:
    std::string path_;
    std::optional<std::string> indexField_;
    bool preserveNullAndEmpty_;
    std::deque<BSONObj> pending_;
};

// {$replaceRoot: {newRoot: <expression>}} or {$replaceWith: <expression>}.
class DocumentSourceReplaceRoot : public DocumentSource {
public:
    DocumentSourceReplaceRoot(BSONObj spec, std::unique_ptr<Expression> newRoot)
        : DocumentSource("$replaceRoot"), spec_(std::move(spec)), newRoot_(std::move(newRoot)) {}

    std::optional<BSONObj> getNext() override;
    BSONObj serialize() const override;

private:
    BSONObj spec_;
    std::unique_ptr<Expression> newRoot_;
};

} // namespace mongo
