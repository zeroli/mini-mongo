#include "mongo/db/pipeline/document_source.h"

#include "mongo/bson/bsonmisc.h"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/bson/dotted_path_support.h"
#include "mongo/db/exec/sort.h"
#include "mongo/db/matcher/expression_parser.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

BSONObj wrap(const char* stageName, const BSONElement& spec) {
    BSONObjBuilder builder;
    builder.appendAs(spec, stageName);
    return builder.obj();
}

std::vector<std::string> splitPath(std::string_view path) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (true) {
        const std::size_t dot = path.find('.', start);
        parts.emplace_back(path.substr(start, dot - start));
        if (dot == std::string_view::npos) {
            return parts;
        }
        start = dot + 1;
    }
}

// A copy of `doc` with the field at parts[index..] set to `value`, or removed if `value` is EOO.
// The field keeps its position; a new field is appended.
BSONObj setPath(const BSONObj& doc, const std::vector<std::string>& parts, std::size_t index, const BSONElement& value) {
    const bool last = index + 1 == parts.size();
    BSONObjBuilder builder;
    bool found = false;
    for (const BSONElement& element : doc) {
        if (element.fieldNameStringData() != parts[index]) {
            builder.append(element);
            continue;
        }
        found = true;
        if (last) {
            if (!value.eoo()) {
                builder.appendAs(value, parts[index]);
            }
        } else {
            const BSONObj child = element.type() == Object ? element.embeddedObject() : BSONObj();
            builder.append(parts[index], setPath(child, parts, index + 1, value));
        }
    }
    if (!found && !value.eoo()) {
        if (last) {
            builder.appendAs(value, parts[index]);
        } else {
            builder.append(parts[index], setPath(BSONObj(), parts, index + 1, value));
        }
    }
    return builder.obj();
}

long long parseCount(const BSONElement& spec, const char* stage, int notNumberCode) {
    uassert(notNumberCode, std::string("the ") + stage + " must be specified as a number", spec.isNumber());
    const double value = spec.numberDouble();
    uassert(15957, std::string("the ") + stage + " must be an integer", value == static_cast<double>(spec.numberLong()));
    return spec.numberLong();
}

std::unique_ptr<DocumentSource> parseUnwind(const BSONElement& spec) {
    std::string path;
    std::optional<std::string> indexField;
    bool preserve = false;
    if (spec.type() == String) {
        path = spec.str();
    } else if (spec.type() == Object) {
        for (const BSONElement& option : spec.embeddedObject()) {
            const std::string_view name = option.fieldNameStringData();
            if (name == "path") {
                uassert(28808, "expected a string as the path for $unwind stage", option.type() == String);
                path = option.str();
            } else if (name == "includeArrayIndex") {
                uassert(28810, "expected a non-empty string for the includeArrayIndex option to $unwind stage",
                        option.type() == String && !option.str().empty());
                indexField = option.str();
            } else if (name == "preserveNullAndEmptyArrays") {
                uassert(28809, "expected a boolean for the preserveNullAndEmptyArrays option to $unwind stage",
                        option.type() == Bool);
                preserve = option.boolean();
            } else {
                uasserted(28811, "unrecognized option to $unwind stage: " + std::string(name));
            }
        }
        uassert(28812, "no path specified to $unwind stage", !path.empty());
    } else {
        uasserted(15981,
                  std::string("expected either a string or an object as specification for $unwind stage, got ") +
                      typeName(spec.type()));
    }
    uassert(28818, "path option to $unwind stage should be prefixed with a '$': " + path,
            !path.empty() && path.front() == '$');
    return std::make_unique<DocumentSourceUnwind>(path.substr(1), indexField, preserve);
}

} // namespace

std::vector<std::unique_ptr<DocumentSource>> DocumentSource::parse(const BSONObj& stageSpec) {
    uassert(40323, "A pipeline stage specification object must contain exactly one field.", stageSpec.nFields() == 1);
    const BSONElement spec = stageSpec.firstElement();
    const std::string_view name = spec.fieldNameStringData();
    std::vector<std::unique_ptr<DocumentSource>> stages;

    if (name == "$match") {
        uassert(15959, "the match filter must be an expression in an object", spec.type() == Object);
        stages.push_back(std::make_unique<DocumentSourceMatch>(spec.embeddedObject()));
    } else if (name == "$project") {
        uassert(15969, "$project specification must be an object", spec.type() == Object);
        stages.push_back(std::make_unique<DocumentSourceTransform>(
            "$project", spec.embeddedObject().getOwned(), ProjectionExecutor::parseProject(spec.embeddedObject())));
    } else if (name == "$addFields" || name == "$set") {
        uassert(40272, std::string(name) + " specification stage must be an object, got " + typeName(spec.type()),
                spec.type() == Object);
        stages.push_back(std::make_unique<DocumentSourceTransform>(
            name == "$set" ? "$set" : "$addFields",
            spec.embeddedObject().getOwned(),
            ProjectionExecutor::parseAddFields(spec.embeddedObject())));
    } else if (name == "$unset") {
        stages.push_back(std::make_unique<DocumentSourceTransform>(
            "$unset", wrap("", spec), ProjectionExecutor::parseUnset(spec)));
    } else if (name == "$group") {
        uassert(15947, "a group's fields must be specified in an object", spec.type() == Object);
        stages.push_back(std::make_unique<DocumentSourceGroup>(spec.embeddedObject()));
    } else if (name == "$sort") {
        uassert(15973, "the $sort key specification must be an object", spec.type() == Object);
        uassert(15976, "$sort stage must have at least one sort key", !spec.embeddedObject().isEmpty());
        stages.push_back(std::make_unique<DocumentSourceSort>(uassertStatusOK(SortPattern::parse(spec.embeddedObject()))));
    } else if (name == "$limit") {
        const long long limit = parseCount(spec, "limit", 15957);
        uassert(15958, "the limit must be positive", limit > 0);
        stages.push_back(std::make_unique<DocumentSourceLimit>(limit));
    } else if (name == "$skip") {
        const long long skip = parseCount(spec, "skip", 15972);
        uassert(15956, "invalid argument to $skip stage: Expected a non-negative number", skip >= 0);
        stages.push_back(std::make_unique<DocumentSourceSkip>(skip));
    } else if (name == "$unwind") {
        stages.push_back(parseUnwind(spec));
    } else if (name == "$count") {
        uassert(40156, "the count field must be a non-empty string", spec.type() == String && !spec.str().empty());
        const std::string field = spec.str();
        uassert(40158, "the count field cannot be a $-prefixed path", field.front() != '$');
        uassert(40160, "the count field cannot contain '.'", field.find('.') == std::string::npos);
        // {$count: "n"} is {$group: {_id: null, n: {$sum: 1}}}, {$project: {_id: 0}}.
        stages.push_back(std::make_unique<DocumentSourceGroup>(BSON("_id" << BSONNULL << field << BSON("$sum" << 1))));
        const BSONObj project = BSON("_id" << 0);
        stages.push_back(
            std::make_unique<DocumentSourceTransform>("$project", project, ProjectionExecutor::parseProject(project)));
    } else if (name == "$replaceRoot" || name == "$replaceWith") {
        BSONElement newRoot = spec;
        if (name == "$replaceRoot") {
            uassert(40229, "expected an object as specification for $replaceRoot stage", spec.type() == Object);
            newRoot = spec.embeddedObject()["newRoot"];
            uassert(40231, "no newRoot specified for the $replaceRoot stage", !newRoot.eoo());
        }
        stages.push_back(
            std::make_unique<DocumentSourceReplaceRoot>(wrap("newRoot", newRoot), Expression::parseOperand(newRoot)));
    } else {
        uasserted(40324, "Unrecognized pipeline stage name: '" + std::string(name) + "'");
    }
    return stages;
}

// --- $cursor ----------------------------------------------------------------------------------

std::optional<BSONObj> DocumentSourceCursor::getNext() {
    BSONObj doc;
    if (executor_->getNext(&doc) == PlanExecutor::ADVANCED) {
        return doc;
    }
    return std::nullopt;
}

BSONObj DocumentSourceCursor::serialize() const {
    BSONObjBuilder builder;
    BSONObjBuilder cursor(builder.subobjStart("$cursor"));
    BSONObjBuilder planner(cursor.subobjStart("queryPlanner"));
    planner.append("namespace", executor_->nss().ns());
    if (const CanonicalQuery* query = executor_->getCanonicalQuery()) {
        planner.append("parsedQuery", query->root()->serialize());
    }
    for (const BSONElement& field : executor_->explainQueryPlanner()) {
        planner.append(field);
    }
    planner.done();
    cursor.done();
    return builder.obj();
}

// --- $match -----------------------------------------------------------------------------------

DocumentSourceMatch::DocumentSourceMatch(const BSONObj& filter)
    : DocumentSource("$match"),
      filter_(filter.getOwned()),
      expression_(uassertStatusOK(MatchExpressionParser::parse(filter_))) {}

std::optional<BSONObj> DocumentSourceMatch::getNext() {
    while (auto doc = source_->getNext()) {
        if (expression_->matchesBSON(*doc)) {
            return doc;
        }
    }
    return std::nullopt;
}

BSONObj DocumentSourceMatch::serialize() const {
    return BSON("$match" << filter_);
}

// --- $project / $addFields / $unset -----------------------------------------------------------

std::optional<BSONObj> DocumentSourceTransform::getNext() {
    auto doc = source_->getNext();
    if (!doc) {
        return std::nullopt;
    }
    return executor_->apply(*doc);
}

BSONObj DocumentSourceTransform::serialize() const {
    BSONObjBuilder builder;
    if (std::string_view(name()) == "$unset") {
        builder.appendAs(spec_.firstElement(), name());
    } else {
        builder.append(name(), spec_);
    }
    return builder.obj();
}

// --- $group -----------------------------------------------------------------------------------

DocumentSourceGroup::DocumentSourceGroup(const BSONObj& spec) : DocumentSource("$group"), spec_(spec.getOwned()) {
    for (const BSONElement& field : spec_) {
        const std::string name(field.fieldNameStringData());
        if (name == "_id") {
            idExpression_ = Expression::parseOperand(field);
            continue;
        }
        uassert(40235, "The field name '" + name + "' cannot contain '.'", name.find('.') == std::string::npos);
        uassert(40234, "The field '" + name + "' must be an accumulator object",
                field.type() == Object && field.embeddedObject().nFields() == 1);
        const BSONElement accumulator = field.embeddedObject().firstElement();
        std::string accumulatorName(accumulator.fieldNameStringData());
        std::unique_ptr<Expression> argument;
        if (accumulatorName == "$count") {
            // {$count: {}} counts documents: {$sum: 1}.
            accumulatorName = "$sum";
            argument = Expression::parseOperand(BSON("" << 1).firstElement());
        } else {
            uassert(15952, "unknown group operator '" + accumulatorName + "'", Accumulator::make(accumulatorName));
            argument = Expression::parseOperand(accumulator);
        }
        fields_.push_back(AccumulatedField{name, accumulatorName, std::move(argument)});
    }
    uassert(15955, "a group specification must include an _id", idExpression_ != nullptr);
}

void DocumentSourceGroup::consumeInput() {
    std::map<Value, std::size_t, ValueLess> index;
    while (auto doc = source_->getNext()) {
        Value key = idExpression_->evaluate(*doc);
        // A missing key and a null key are the same group.
        if (key.missing()) {
            key = Value::null();
        }
        auto it = index.find(key);
        if (it == index.end()) {
            Group group;
            group.key = key;
            for (const AccumulatedField& field : fields_) {
                group.accumulators.push_back(Accumulator::make(field.accumulator));
            }
            groups_.push_back(std::move(group));
            it = index.emplace(key, groups_.size() - 1).first;
        }
        Group& group = groups_[it->second];
        for (std::size_t i = 0; i < fields_.size(); ++i) {
            group.accumulators[i]->process(fields_[i].argument->evaluate(*doc));
        }
    }
    consumed_ = true;
}

std::optional<BSONObj> DocumentSourceGroup::getNext() {
    if (!consumed_) {
        consumeInput();
    }
    if (nextGroup_ >= groups_.size()) {
        return std::nullopt;
    }
    const Group& group = groups_[nextGroup_++];
    BSONObjBuilder builder;
    group.key.appendTo(builder, "_id");
    for (std::size_t i = 0; i < fields_.size(); ++i) {
        group.accumulators[i]->getValue().appendTo(builder, fields_[i].name);
    }
    return builder.obj();
}

BSONObj DocumentSourceGroup::serialize() const {
    return BSON("$group" << spec_);
}

// --- $sort ------------------------------------------------------------------------------------

std::optional<BSONObj> DocumentSourceSort::getNext() {
    if (!sorted_) {
        std::vector<std::pair<BSONObj, BSONObj>> keyed;
        std::size_t memory = 0;
        while (auto doc = source_->getNext()) {
            memory += static_cast<std::size_t>(doc->objsize());
            uassert(ErrorCodes::QueryExceededMemoryLimitNoDiskUseAllowed,
                    "Sort exceeded memory limit of " + std::to_string(kMaxBlockingSortMemoryBytes) +
                        " bytes, but did not opt in to external sorting.",
                    memory <= kMaxBlockingSortMemoryBytes);
            keyed.emplace_back(pattern_.computeSortKey(*doc), *doc);
        }
        std::stable_sort(keyed.begin(), keyed.end(), [&](const auto& left, const auto& right) {
            return pattern_.compareSortKeys(left.first, right.first) < 0;
        });
        if (limit_ && static_cast<long long>(keyed.size()) > *limit_) {
            keyed.resize(static_cast<std::size_t>(*limit_));
        }
        for (auto& [key, doc] : keyed) {
            output_.push_back(std::move(doc));
        }
        sorted_ = true;
    }
    if (output_.empty()) {
        return std::nullopt;
    }
    BSONObj doc = std::move(output_.front());
    output_.pop_front();
    return doc;
}

BSONObj DocumentSourceSort::serialize() const {
    if (!limit_) {
        return BSON("$sort" << pattern_.spec());
    }
    return BSON("$sort" << BSON("sortKey" << pattern_.spec() << "limit" << *limit_));
}

// --- $limit / $skip ---------------------------------------------------------------------------

std::optional<BSONObj> DocumentSourceLimit::getNext() {
    if (returned_ >= limit_) {
        return std::nullopt;
    }
    auto doc = source_->getNext();
    if (doc) {
        ++returned_;
    }
    return doc;
}

BSONObj DocumentSourceLimit::serialize() const {
    return BSON("$limit" << limit_);
}

std::optional<BSONObj> DocumentSourceSkip::getNext() {
    while (skipped_ < skip_) {
        if (!source_->getNext()) {
            return std::nullopt;
        }
        ++skipped_;
    }
    return source_->getNext();
}

BSONObj DocumentSourceSkip::serialize() const {
    return BSON("$skip" << skip_);
}

// --- $unwind ----------------------------------------------------------------------------------

std::optional<BSONObj> DocumentSourceUnwind::getNext() {
    const std::vector<std::string> parts = splitPath(path_);
    const std::vector<std::string> indexParts = indexField_ ? splitPath(*indexField_) : std::vector<std::string>();
    const BSONObj nullHolder = BSON("" << BSONNULL);
    while (pending_.empty()) {
        auto doc = source_->getNext();
        if (!doc) {
            return std::nullopt;
        }
        const BSONElement value = dotted_path_support::extractElementAtPath(*doc, path_);
        const auto withIndex = [&](const BSONObj& out, const BSONElement& index) {
            return indexField_ ? setPath(out, indexParts, 0, index) : out;
        };
        if (value.type() == Array && !value.embeddedObject().isEmpty()) {
            long long i = 0;
            for (const BSONElement& item : value.embeddedObject()) {
                const BSONObj indexHolder = BSON("" << i++);
                pending_.push_back(withIndex(setPath(*doc, parts, 0, item), indexHolder.firstElement()));
            }
        } else if (value.type() == Array || value.eoo() || value.type() == jstNULL) {
            if (preserveNullAndEmpty_) {
                // An empty array disappears; null and missing stay as they are.
                const BSONObj out = value.type() == Array ? setPath(*doc, parts, 0, BSONElement()) : *doc;
                pending_.push_back(withIndex(out, nullHolder.firstElement()));
            }
        } else {
            // A non-array value is unwound as a one-element array.
            pending_.push_back(withIndex(*doc, nullHolder.firstElement()));
        }
    }
    BSONObj doc = std::move(pending_.front());
    pending_.pop_front();
    return doc;
}

BSONObj DocumentSourceUnwind::serialize() const {
    BSONObjBuilder spec;
    spec.append("path", "$" + path_);
    if (indexField_) {
        spec.append("includeArrayIndex", *indexField_);
    }
    if (preserveNullAndEmpty_) {
        spec.append("preserveNullAndEmptyArrays", true);
    }
    return BSON("$unwind" << spec.obj());
}

// --- $replaceRoot -----------------------------------------------------------------------------

std::optional<BSONObj> DocumentSourceReplaceRoot::getNext() {
    auto doc = source_->getNext();
    if (!doc) {
        return std::nullopt;
    }
    const Value newRoot = newRoot_->evaluate(*doc);
    uassert(40228,
            "'newRoot' expression must evaluate to an object, but resulting value was: " + newRoot.toString() +
                ". Type of resulting value: '" + newRoot.typeName() + "'. Input document: " + doc->toString(),
            !newRoot.missing() && newRoot.type() == Object);
    return newRoot.element().embeddedObject().getOwned();
}

BSONObj DocumentSourceReplaceRoot::serialize() const {
    return BSON("$replaceRoot" << spec_);
}

} // namespace mongo
