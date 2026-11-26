#include "mongo/db/pipeline/projection_executor.h"

#include <functional>

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

std::vector<std::string_view> splitPath(std::string_view path) {
    std::vector<std::string_view> parts;
    std::size_t start = 0;
    while (true) {
        const std::size_t dot = path.find('.', start);
        parts.push_back(path.substr(start, dot - start));
        if (dot == std::string_view::npos) {
            return parts;
        }
        start = dot + 1;
    }
}

} // namespace

ProjectionExecutor::Node& ProjectionExecutor::makePath(std::string_view path) {
    Node* node = &root_;
    const auto parts = splitPath(path);
    for (std::size_t i = 0; i < parts.size(); ++i) {
        uassert(40352, "FieldPath cannot be constructed with empty string", !parts[i].empty());
        uassert(16410, "FieldPath field names may not start with '$'.", parts[i].front() != '$');
        auto it = node->children.find(parts[i]);
        const bool last = i + 1 == parts.size();
        if (it == node->children.end()) {
            it = node->children.emplace(std::string(parts[i]), Node()).first;
            node->order.emplace_back(parts[i]);
        } else if (last || it->second.kind != Node::Kind::kSubtree) {
            // {a: 1, "a.b": 1} or {"a.b": 1, "a.b.c": 1}.
            uasserted(31250, "Invalid $project :: caused by :: Path collision at " + std::string(path));
        }
        node = &it->second;
    }
    return *node;
}

void ProjectionExecutor::addLeaf(const std::string& path, const BSONElement& value, bool isTopLevel) {
    const bool isBoolean = value.isNumber() || value.type() == Bool;
    if (mode_ != Mode::kAddFields && isBoolean) {
        const bool include = value.trueValue();
        if (isTopLevel && path == "_id") {
            includeId_ = include;
            return;
        }
        Node& node = makePath(path);
        node.kind = include ? Node::Kind::kInclude : Node::Kind::kExclude;
        std::string& first = include ? firstInclusion_ : firstExclusion_;
        if (first.empty()) {
            first = path;
        }
        return;
    }
    Node& node = makePath(path);
    node.kind = Node::Kind::kComputed;
    node.expression = Expression::parseOperand(value);
    if (firstInclusion_.empty()) {
        firstInclusion_ = path;
    }
}

void ProjectionExecutor::parseLevel(const BSONObj& spec, const std::string& prefix, bool isTopLevel) {
    for (const BSONElement& element : spec) {
        const std::string name(element.fieldNameStringData());
        const std::string path = prefix.empty() ? name : prefix + "." + name;
        const bool nestedSpec = element.type() == Object &&
            (element.embeddedObject().isEmpty() ||
             element.embeddedObject().firstElement().fieldNameStringData().substr(0, 1) != "$");
        if (!nestedSpec) {
            addLeaf(path, element, isTopLevel);
            continue;
        }
        uassert(51270,
                "Invalid $project :: caused by :: An empty sub-projection is not a valid value. Found empty object "
                "at path",
                !element.embeddedObject().isEmpty());
        parseLevel(element.embeddedObject(), path, false);
    }
}

std::unique_ptr<ProjectionExecutor> ProjectionExecutor::parseProject(const BSONObj& spec) {
    uassert(51272,
            "Invalid $project :: caused by :: projection specification must have at least one field",
            !spec.isEmpty());
    std::unique_ptr<ProjectionExecutor> executor(new ProjectionExecutor(Mode::kInclusion));
    executor->parseLevel(spec, "", true);
    const bool inclusion = !executor->firstInclusion_.empty();
    uassert(31254,
            "Invalid $project :: caused by :: Cannot do exclusion on field " + executor->firstExclusion_ +
                " in inclusion projection",
            !inclusion || executor->firstExclusion_.empty());
    Node& root = executor->root_;
    if (inclusion) {
        if (executor->includeId_.value_or(true) && root.children.find("_id") == root.children.end()) {
            Node id;
            id.kind = Node::Kind::kInclude;
            root.children.emplace("_id", std::move(id));
            root.order.insert(root.order.begin(), "_id");
        }
    } else {
        executor->mode_ = Mode::kExclusion;
        if (!executor->includeId_.value_or(true)) {
            executor->makePath("_id").kind = Node::Kind::kExclude;
        }
    }
    return executor;
}

std::unique_ptr<ProjectionExecutor> ProjectionExecutor::parseAddFields(const BSONObj& spec) {
    uassert(40177, "Invalid $addFields :: caused by :: specification must have at least one field", !spec.isEmpty());
    std::unique_ptr<ProjectionExecutor> executor(new ProjectionExecutor(Mode::kAddFields));
    executor->parseLevel(spec, "", true);
    return executor;
}

std::unique_ptr<ProjectionExecutor> ProjectionExecutor::parseUnset(const BSONElement& spec) {
    std::vector<std::string> paths;
    if (spec.type() == String) {
        paths.push_back(spec.str());
    } else if (spec.type() == Array) {
        for (const BSONElement& path : spec.embeddedObject()) {
            uassert(31120, "$unset specification must be a string or an array containing only string values",
                    path.type() == String);
            paths.push_back(path.str());
        }
    } else {
        uasserted(31002, "$unset specification must be a string or an array");
    }
    uassert(31119, "$unset specification must be a string or an array with at least one field", !paths.empty());
    std::unique_ptr<ProjectionExecutor> executor(new ProjectionExecutor(Mode::kExclusion));
    for (const std::string& path : paths) {
        executor->makePath(path).kind = Node::Kind::kExclude;
    }
    return executor;
}

BSONObj ProjectionExecutor::apply(const BSONObj& doc) const {
    switch (mode_) {
        case Mode::kInclusion:
            return applyInclusion(doc, root_, doc);
        case Mode::kExclusion:
            return applyExclusion(doc, root_);
        case Mode::kAddFields:
            return applyAddFields(doc, root_, doc);
    }
    return doc;
}

BSONObj ProjectionExecutor::applyInclusion(const BSONObj& obj, const Node& node, const BSONObj& root) const {
    const std::function<bool(const Node&)> hasComputed = [&](const Node& current) {
        if (current.kind == Node::Kind::kComputed) {
            return true;
        }
        for (const auto& [name, child] : current.children) {
            if (hasComputed(child)) {
                return true;
            }
        }
        return false;
    };

    BSONObjBuilder builder;
    for (const BSONElement& element : obj) {
        const auto it = node.children.find(element.fieldNameStringData());
        if (it == node.children.end()) {
            continue;
        }
        const Node& child = it->second;
        if (child.kind == Node::Kind::kInclude) {
            builder.append(element);
        } else if (child.kind == Node::Kind::kSubtree) {
            if (element.type() == Object) {
                builder.append(element.fieldNameStringData(), applyInclusion(element.embeddedObject(), child, root));
            } else if (element.type() == Array) {
                builder.appendArray(element.fieldNameStringData(), applyToArray(element.embeddedObject(), child, root));
            }
        }
    }
    // Computed fields come after the kept ones, in spec order.
    for (const std::string& name : node.order) {
        const Node& child = node.children.find(name)->second;
        if (child.kind == Node::Kind::kComputed) {
            child.expression->evaluate(root).appendTo(builder, name);
        } else if (child.kind == Node::Kind::kSubtree && !obj.hasField(name) && hasComputed(child)) {
            builder.append(name, applyInclusion(BSONObj(), child, root));
        }
    }
    return builder.obj();
}

BSONObj ProjectionExecutor::applyExclusion(const BSONObj& obj, const Node& node) const {
    BSONObjBuilder builder;
    for (const BSONElement& element : obj) {
        const auto it = node.children.find(element.fieldNameStringData());
        if (it == node.children.end()) {
            builder.append(element);
            continue;
        }
        const Node& child = it->second;
        if (child.kind == Node::Kind::kExclude) {
            continue;
        }
        if (element.type() == Object) {
            builder.append(element.fieldNameStringData(), applyExclusion(element.embeddedObject(), child));
        } else if (element.type() == Array) {
            builder.appendArray(element.fieldNameStringData(), applyToArray(element.embeddedObject(), child, obj));
        } else {
            builder.append(element);
        }
    }
    return builder.obj();
}

BSONObj ProjectionExecutor::applyAddFields(const BSONObj& obj, const Node& node, const BSONObj& root) const {
    BSONObjBuilder builder;
    for (const BSONElement& element : obj) {
        const auto it = node.children.find(element.fieldNameStringData());
        if (it == node.children.end()) {
            builder.append(element);
            continue;
        }
        const Node& child = it->second;
        const std::string_view name = element.fieldNameStringData();
        if (child.kind == Node::Kind::kComputed) {
            // Evaluating to missing ($$REMOVE) removes the field.
            child.expression->evaluate(root).appendTo(builder, name);
        } else if (element.type() == Object) {
            builder.append(name, applyAddFields(element.embeddedObject(), child, root));
        } else if (element.type() == Array) {
            builder.appendArray(name, applyToArray(element.embeddedObject(), child, root));
        } else {
            builder.append(name, applyAddFields(BSONObj(), child, root));
        }
    }
    for (const std::string& name : node.order) {
        if (obj.hasField(name)) {
            continue;
        }
        const Node& child = node.children.find(name)->second;
        if (child.kind == Node::Kind::kComputed) {
            child.expression->evaluate(root).appendTo(builder, name);
        } else {
            builder.append(name, applyAddFields(BSONObj(), child, root));
        }
    }
    return builder.obj();
}

BSONObj ProjectionExecutor::applyToArray(const BSONObj& array, const Node& node, const BSONObj& root) const {
    BSONArrayBuilder builder;
    for (const BSONElement& element : array) {
        if (element.type() == Object) {
            const BSONObj item = element.embeddedObject();
            switch (mode_) {
                case Mode::kInclusion:
                    builder.append(applyInclusion(item, node, root));
                    break;
                case Mode::kExclusion:
                    builder.append(applyExclusion(item, node));
                    break;
                case Mode::kAddFields:
                    builder.append(applyAddFields(item, node, root));
                    break;
            }
        } else if (element.type() == Array) {
            builder.append(BSONArray(applyToArray(element.embeddedObject(), node, root)));
        } else if (mode_ == Mode::kExclusion) {
            builder.append(element);
        } else if (mode_ == Mode::kAddFields) {
            builder.append(applyAddFields(BSONObj(), node, root));
        }
        // An inclusion projection drops scalars inside arrays.
    }
    return builder.arr();
}

} // namespace mongo
