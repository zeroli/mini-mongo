#include "mongo/db/query/projection.h"

#include <optional>

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/field_ref.h"

namespace mongo {

StatusWith<Projection> Projection::parse(const BSONObj& spec) {
    Projection projection;
    std::optional<Type> type;
    for (BSONElement element : spec) {
        const std::string_view name = element.fieldNameStringData();
        if (element.type() == Object && !element.embeddedObject().isEmpty() &&
            element.embeddedObject().firstElement().fieldNameStringData().substr(0, 1) == "$") {
            return Status(ErrorCodes::NotImplemented,
                          "projection operator " +
                              std::string(element.embeddedObject().firstElement().fieldNameStringData()) +
                              " is not supported");
        }
        if (!element.isNumber() && element.type() != Bool) {
            return Status(ErrorCodes::NotImplemented,
                          "computed projection fields are not supported: " + element.toString());
        }
        const FieldRef path(name);
        for (std::size_t i = 0; i < path.numParts(); ++i) {
            const std::string_view part = path.getPart(i);
            if (part.empty()) {
                return Status(ErrorCodes::BadValue, "FieldPath field names may not be empty strings.");
            }
            if (part[0] == '$') {
                return Status(ErrorCodes::NotImplemented,
                              "positional and $-prefixed projection paths are not supported: " + std::string(name));
            }
        }

        const bool include = element.trueValue();
        if (name == "_id") {
            projection.includeId_ = include;
            continue;
        }
        const Type elementType = include ? Type::kInclusion : Type::kExclusion;
        if (type && *type != elementType) {
            return include ? Status(static_cast<ErrorCodes::Error>(31253),
                                    "Cannot do inclusion on field " + std::string(name) + " in exclusion projection")
                           : Status(static_cast<ErrorCodes::Error>(31254),
                                    "Cannot do exclusion on field " + std::string(name) + " in inclusion projection");
        }
        type = elementType;
        if (Status status = projection.addPath(name); !status.isOK()) {
            return status;
        }
    }
    // {_id: 0} alone is an exclusion; {_id: 1} alone is an inclusion of just _id.
    projection.type_ = type ? *type : (projection.includeId_ ? Type::kInclusion : Type::kExclusion);
    return projection;
}

Status Projection::addPath(std::string_view path) {
    const FieldRef fieldRef(path);
    Node* node = &root_;
    for (std::size_t i = 0; i < fieldRef.numParts(); ++i) {
        const std::string part(fieldRef.getPart(i));
        const bool isLast = i + 1 == fieldRef.numParts();
        auto it = node->children.find(part);
        if (isLast) {
            if (it != node->children.end()) {
                return Status(static_cast<ErrorCodes::Error>(31250), "Path collision at " + std::string(path));
            }
            node->children[part].isLeaf = true;
            return Status::OK();
        }
        if (it != node->children.end() && it->second.isLeaf) {
            return Status(static_cast<ErrorCodes::Error>(31249),
                          "Path collision at " + std::string(path) + " remaining portion " +
                              fieldRef.dottedField(i + 1));
        }
        node = &node->children[part];
    }
    return Status::OK();
}

BSONObj Projection::apply(const BSONObj& doc) const {
    return applyToObject(doc, root_, true);
}

BSONObj Projection::applyToObject(const BSONObj& obj, const Node& node, bool isTopLevel) const {
    const bool inclusion = type_ == Type::kInclusion;
    BSONObjBuilder builder;
    for (BSONElement element : obj) {
        const std::string_view name = element.fieldNameStringData();
        if (isTopLevel && name == "_id") {
            if (includeId_) {
                builder.append(element);
            }
            continue;
        }
        const auto it = node.children.find(name);
        if (it == node.children.end()) {
            // Unmentioned fields are dropped by inclusion and kept by exclusion.
            if (!inclusion) {
                builder.append(element);
            }
            continue;
        }
        const Node& child = it->second;
        if (child.isLeaf) {
            if (inclusion) {
                builder.append(element);
            }
            continue;
        }
        // The spec continues below this field ("a.b"): descend into objects and arrays.
        if (element.type() == Object) {
            builder.append(name, applyToObject(element.embeddedObject(), child, false));
        } else if (element.type() == Array) {
            builder.appendArray(name, applyToArray(element.embeddedObject(), child));
        } else if (!inclusion) {
            builder.append(element);
        }
    }
    return builder.obj();
}

BSONObj Projection::applyToArray(const BSONObj& array, const Node& node) const {
    BSONArrayBuilder builder;
    for (BSONElement item : array) {
        if (item.type() == Object) {
            builder.append(applyToObject(item.embeddedObject(), node, false));
        } else if (item.type() == Array) {
            builder.append(BSONArray(applyToArray(item.embeddedObject(), node)));
        } else if (type_ == Type::kExclusion) {
            // "a.b" cannot reach into a scalar: inclusion drops it, exclusion keeps it.
            builder.append(item);
        }
    }
    return builder.arr();
}

} // namespace mongo
