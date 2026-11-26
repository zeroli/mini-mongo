#include "mongo/db/update/update_driver.h"

#include <cmath>

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/bson/dotted_path_support.h"
#include "mongo/db/matcher/expression_leaf.h"
#include "mongo/db/update/modifier_nodes.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

bool startsWithDollar(std::string_view name) {
    return !name.empty() && name[0] == '$';
}

// Validates an update path; returns whether it contains the positional "$".
bool validatePath(const FieldRef& path, std::string_view text) {
    uassert(ErrorCodes::EmptyFieldName, "An empty update path is not valid.", !text.empty());
    bool positional = false;
    for (std::size_t i = 0; i < path.numParts(); ++i) {
        const std::string_view part = path.getPart(i);
        uassert(ErrorCodes::EmptyFieldName,
                "The update path '" + std::string(text) + "' contains an empty field name, which is not allowed.",
                !part.empty());
        if (part == "$" || part == "$[]") {
            uassert(ErrorCodes::BadValue,
                    "Cannot have positional (i.e. '$') element in the first component in path '" + std::string(text) + "'",
                    i > 0);
            if (part == "$") {
                uassert(ErrorCodes::BadValue,
                        "Too many positional (i.e. '$') elements found in path '" + std::string(text) + "'",
                        !positional);
                positional = true;
            }
        } else if (part.substr(0, 2) == "$[") {
            uasserted(ErrorCodes::NotImplemented, "arrayFilters ($[<identifier>]) are not supported: " + std::string(text));
        } else if (startsWithDollar(part)) {
            uasserted(ErrorCodes::DollarPrefixedFieldName,
                      "The dollar ($) prefixed field '" + std::string(part) + "' in '" + std::string(text) +
                          "' is not valid for storage.");
        }
    }
    return positional;
}

long long requireInteger(const BSONElement& element, const std::string& what) {
    uassert(ErrorCodes::BadValue,
            what + " must be an integer but it was " + element.toString(false),
            element.isNumber() && element.numberDouble() == std::floor(element.numberDouble()));
    return element.numberLong();
}

PushNode::Spec parsePush(const BSONElement& argument) {
    PushNode::Spec spec;
    const bool modifierForm = argument.type() == Object && argument.embeddedObject().hasField("$each");
    if (!modifierForm) {
        BSONArrayBuilder values;
        values.append(argument);
        spec.values = values.arr();
        return spec;
    }
    for (BSONElement clause : argument.embeddedObject()) {
        const std::string_view name = clause.fieldNameStringData();
        if (name == "$each") {
            uassert(ErrorCodes::BadValue,
                    std::string("The argument to $each in $push must be an array but it was of type: ") +
                        typeName(clause.type()),
                    clause.type() == Array);
            spec.values = clause.embeddedObject().getOwned();
        } else if (name == "$position") {
            spec.position = requireInteger(clause, "The value for $position");
        } else if (name == "$slice") {
            spec.slice = requireInteger(clause, "The value for $slice");
        } else if (name == "$sort") {
            if (clause.isNumber()) {
                uassert(ErrorCodes::BadValue,
                        "The $sort element value must be either 1 or -1",
                        clause.numberDouble() == 1 || clause.numberDouble() == -1);
                spec.sortDirection = clause.numberInt();
            } else {
                uassert(ErrorCodes::BadValue,
                        "The $sort is invalid: use 1/-1 to sort the whole element, or {field:1/-1} to sort embedded fields",
                        clause.type() == Object && !clause.embeddedObject().isEmpty());
                spec.sortPattern = uassertStatusOK(SortPattern::parse(clause.embeddedObject()));
            }
        } else {
            uasserted(ErrorCodes::BadValue, "Unrecognized clause in $push: " + std::string(name));
        }
    }
    return spec;
}

BSONObj parseAddToSetValues(const BSONElement& argument) {
    if (argument.type() == Object && argument.embeddedObject().hasField("$each")) {
        const BSONObj spec = argument.embeddedObject();
        uassert(ErrorCodes::BadValue,
                "Found unexpected fields after $each in $addToSet: " + spec.toString(),
                spec.nFields() == 1);
        uassert(ErrorCodes::TypeMismatch,
                std::string("The argument to $each in $addToSet must be an array but it was of type ") +
                    typeName(spec["$each"].type()),
                spec["$each"].type() == Array);
        return spec["$each"].embeddedObject();
    }
    BSONArrayBuilder values;
    values.append(argument);
    return values.arr();
}

// Collects equality conditions of an upsert's query into {$set: {path: value}} form.
void collectEqualities(const MatchExpression& expression, BSONObjBuilder& set) {
    if (expression.matchType() == MatchExpression::AND) {
        for (std::size_t i = 0; i < expression.numChildren(); ++i) {
            collectEqualities(*expression.getChild(i), set);
        }
        return;
    }
    if (expression.matchType() == MatchExpression::EQ) {
        const auto& comparison = static_cast<const ComparisonMatchExpression&>(expression);
        set.appendAs(comparison.getData(), comparison.path());
    }
}

} // namespace

StatusWith<std::unique_ptr<UpdateDriver>> UpdateDriver::parse(const BSONObj& update) {
    auto driver = std::make_unique<UpdateDriver>();
    if (update.isEmpty() || !startsWithDollar(update.firstElement().fieldNameStringData())) {
        for (BSONElement element : update) {
            if (startsWithDollar(element.fieldNameStringData())) {
                return Status(ErrorCodes::DollarPrefixedFieldName,
                              "The dollar ($) prefixed field '" + std::string(element.fieldNameStringData()) +
                                  "' in '" + std::string(element.fieldNameStringData()) +
                                  "' is not allowed in the context of an update's replacement document. "
                                  "Consider using an aggregation pipeline with $replaceWith.");
            }
        }
        driver->isReplacement_ = true;
        driver->replacement_ = update.getOwned();
        return StatusWith<std::unique_ptr<UpdateDriver>>(std::move(driver));
    }

    try {
        for (BSONElement modifier : update) {
            const std::string_view op = modifier.fieldNameStringData();
            uassert(ErrorCodes::FailedToParse,
                    "Unknown modifier: " + std::string(op) +
                        ". Expected a valid update modifier or pipeline-style update specified as an array",
                    startsWithDollar(op));
            uassert(ErrorCodes::FailedToParse,
                    std::string("Modifiers operate on fields but we found type ") + typeName(modifier.type()) +
                        " instead. For example: {$mod: {<field>: ...}} not {" + std::string(op) + ": " +
                        modifier.toString(false) + "}",
                    modifier.type() == Object);

            for (BSONElement argument : modifier.embeddedObject()) {
                const std::string_view pathText = argument.fieldNameStringData();
                const FieldRef path(pathText);
                driver->hasPositional_ |= validatePath(path, pathText);

                std::unique_ptr<ModifierNode> node;
                if (op == "$set") {
                    node = std::make_unique<SetNode>(argument, false);
                } else if (op == "$setOnInsert") {
                    node = std::make_unique<SetNode>(argument, true);
                } else if (op == "$unset") {
                    node = std::make_unique<UnsetNode>();
                } else if (op == "$inc") {
                    node = std::make_unique<ArithmeticNode>(ArithmeticNode::Op::kAdd, argument);
                } else if (op == "$mul") {
                    node = std::make_unique<ArithmeticNode>(ArithmeticNode::Op::kMultiply, argument);
                } else if (op == "$min" || op == "$max") {
                    node = std::make_unique<CompareNode>(argument, op == "$max");
                } else if (op == "$currentDate") {
                    bool asTimestamp = false;
                    if (argument.type() == Object) {
                        const BSONElement type = argument.embeddedObject()["$type"];
                        uassert(ErrorCodes::BadValue,
                                "The '$type' string field is required to be 'date' or 'timestamp': {$currentDate: {field : {$type: 'date'}}}",
                                type.type() == String && (type.str() == "date" || type.str() == "timestamp"));
                        asTimestamp = type.str() == "timestamp";
                    } else {
                        uassert(ErrorCodes::BadValue,
                                std::string(typeName(argument.type())) + " is not valid type for $currentDate. Please use a boolean ('true') or a $type expression ({$type: 'timestamp/date'}).",
                                argument.type() == Bool);
                    }
                    node = std::make_unique<CurrentDateNode>(asTimestamp);
                } else if (op == "$rename") {
                    uassert(ErrorCodes::BadValue,
                            "The 'to' field for $rename must be a string: " + argument.toString(),
                            argument.type() == String);
                    const std::string target = argument.str();
                    uassert(ErrorCodes::BadValue,
                            "The source field for $rename may not be dynamic: " + std::string(pathText),
                            std::string_view(pathText).find('$') == std::string_view::npos);
                    uassert(ErrorCodes::BadValue,
                            "The destination field for $rename may not be dynamic: " + target,
                            target.find('$') == std::string::npos);
                    const FieldRef targetPath(target);
                    validatePath(targetPath, target);
                    uassert(ErrorCodes::BadValue,
                            "The source and target field for $rename must differ: " + std::string(pathText),
                            path != targetPath);
                    uassert(ErrorCodes::BadValue,
                            "The source and target field for $rename must not be on the same path: " +
                                std::string(pathText) + ": \"" + target + "\"",
                            !path.isPrefixOf(targetPath) && !targetPath.isPrefixOf(path));
                    uassertStatusOK(driver->root_.addModifier(path, std::make_unique<RenameSourceNode>()));
                    uassertStatusOK(driver->root_.addModifier(
                        targetPath, std::make_unique<RenameDestinationNode>(std::string(pathText))));
                    driver->renameSources_.emplace_back(pathText);
                    driver->renameDestinations_.push_back(target);
                    continue;
                } else if (op == "$push") {
                    node = std::make_unique<PushNode>(parsePush(argument));
                } else if (op == "$addToSet") {
                    node = std::make_unique<AddToSetNode>(parseAddToSetValues(argument));
                } else if (op == "$pull") {
                    node = std::make_unique<PullNode>(argument);
                } else if (op == "$pullAll") {
                    uassert(ErrorCodes::BadValue,
                            std::string("$pullAll requires an array argument but was given a ") + typeName(argument.type()),
                            argument.type() == Array);
                    node = std::make_unique<PullAllNode>(argument.embeddedObject());
                } else if (op == "$pop") {
                    uassert(ErrorCodes::FailedToParse,
                            "$pop expects 1 or -1, found: " + argument.toString(false),
                            argument.isNumber() && (argument.numberDouble() == 1 || argument.numberDouble() == -1));
                    node = std::make_unique<PopNode>(argument.numberDouble() < 0);
                } else {
                    uasserted(ErrorCodes::FailedToParse,
                              "Unknown modifier: " + std::string(op) +
                                  ". Expected a valid update modifier or pipeline-style update specified as an array");
                }
                uassertStatusOK(driver->root_.addModifier(path, std::move(node)));
            }
        }
    } catch (const DBException& exception) {
        return exception.toStatus();
    }
    return StatusWith<std::unique_ptr<UpdateDriver>>(std::move(driver));
}

StatusWith<BSONObj> UpdateDriver::apply(const BSONObj& doc, std::string_view matchedField, bool isInsert) const {
    if (isReplacement_) {
        // The replacement keeps the original _id (the collection rejects a different one), and
        // _id stays the first field.
        const BSONElement replacementId = replacement_["_id"];
        const BSONElement id = replacementId.eoo() ? doc["_id"] : replacementId;
        if (id.eoo()) {
            return replacement_;
        }
        BSONObjBuilder builder;
        builder.appendAs(id, "_id");
        for (BSONElement element : replacement_) {
            if (element.fieldNameStringData() != "_id") {
                builder.append(element);
            }
        }
        return builder.obj();
    }
    try {
        checkRenamePaths(doc);
        const ApplyContext context{doc, matchedField, isInsert, Date_t::now()};
        return root_.apply(doc, context);
    } catch (const DBException& exception) {
        return exception.toStatus();
    }
}

void UpdateDriver::checkRenamePaths(const BSONObj& doc) const {
    const auto check = [&doc](const std::string& path, const char* role) {
        std::string_view rest = path;
        const BSONElement element = dotted_path_support::extractElementAtPathOrArrayAlongPath(doc, rest);
        uassert(ErrorCodes::BadValue,
                std::string("The ") + role + " field cannot be an array element, '" + path + "' in doc with " +
                    element.toString(),
                !(element.type() == Array && !rest.empty()));
    };
    for (const std::string& source : renameSources_) {
        check(source, "source");
    }
    for (const std::string& destination : renameDestinations_) {
        check(destination, "destination");
    }
}

StatusWith<BSONObj> UpdateDriver::makeUpsertDocument(const MatchExpression& query) const {
    BSONObjBuilder equalities;
    collectEqualities(query, equalities);
    BSONObjBuilder setBuilder;
    setBuilder.append("$set", equalities.obj());
    auto seed = UpdateDriver::parse(setBuilder.obj());
    if (!seed.isOK()) {
        return seed.getStatus();
    }
    auto base = seed.getValue()->apply(BSONObj(), "", true);
    if (!base.isOK()) {
        return base;
    }
    return apply(base.getValue(), "", true);
}

} // namespace mongo
