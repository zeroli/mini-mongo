#include "mongo/db/update/update_node.h"

#include <charconv>
#include <optional>

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

// MongoDB refuses to pad an array with more than this many nulls in one update.
constexpr std::size_t kMaxPaddingAllowed = 1'500'000;

std::string joinPath(const std::string& prefix, std::string_view name) {
    return prefix.empty() ? std::string(name) : prefix + "." + std::string(name);
}

std::optional<std::size_t> parseArrayIndex(std::string_view text) {
    std::size_t index = 0;
    if (text.empty() || text.find_first_not_of("0123456789") != std::string_view::npos) {
        return std::nullopt;
    }
    const auto result = std::from_chars(text.data(), text.data() + text.size(), index);
    if (result.ec != std::errc()) {
        return std::nullopt;
    }
    return index;
}

void failPositionalNotFound() {
    uasserted(ErrorCodes::BadValue, "The positional operator did not find the match needed from the query.");
}

} // namespace

Status UpdateTreeNode::addModifier(const FieldRef& path, std::unique_ptr<ModifierNode> modifier) {
    UpdateTreeNode* node = this;
    for (std::size_t i = 0; i < path.numParts(); ++i) {
        if (node->isLeaf()) {
            return Status(ErrorCodes::ConflictingUpdateOperators,
                          "Updating the path '" + path.dottedField() + "' would create a conflict at '" +
                              path.dottedSubstring(0, i) + "'");
        }
        auto& child = node->children_[std::string(path.getPart(i))];
        const bool isLast = i + 1 == path.numParts();
        if (isLast && child) {
            return Status(ErrorCodes::ConflictingUpdateOperators,
                          "Updating the path '" + path.dottedField() + "' would create a conflict at '" +
                              path.dottedField() + "'");
        }
        if (!child) {
            child = std::make_unique<UpdateTreeNode>();
        }
        node = child.get();
    }
    node->modifier_ = std::move(modifier);
    return Status::OK();
}

bool UpdateTreeNode::createsMissingField(const ApplyContext& context) const {
    if (modifier_) {
        return modifier_->createsMissingField(context);
    }
    for (const auto& [name, child] : children_) {
        if (child->createsMissingField(context)) {
            return true;
        }
    }
    return false;
}

// Rebuilds a document while walking it in parallel with the update tree.
class UpdateApplier {
public:
    explicit UpdateApplier(const ApplyContext& context) : context_(context) {}

    // Applies `node`'s children to the fields of `obj`. Untouched fields are copied in order;
    // fields that do not exist yet are created afterwards in sorted order.
    void applyToObject(const BSONObj& obj, const UpdateTreeNode& node, const std::string& prefix, BSONObjBuilder& out) const {
        std::size_t matchedChildren = 0;
        for (BSONElement element : obj) {
            const auto it = node.children_.find(element.fieldNameStringData());
            if (it == node.children_.end()) {
                out.append(element);
                continue;
            }
            ++matchedChildren;
            applyToField(*it->second, element, element.fieldNameStringData(),
                         joinPath(prefix, element.fieldNameStringData()), out, false);
        }
        if (matchedChildren == node.children_.size()) {
            return;
        }
        for (const auto& [name, child] : node.children_) {
            if (obj.hasField(name)) {
                continue;
            }
            if (name == "$" || name == "$[]") {
                // Positional operators need an array to index into.
                if (child->createsMissingField(context_)) {
                    if (name == "$") {
                        failPositionalNotFound();
                    }
                    uasserted(ErrorCodes::BadValue,
                              "The path '" + prefix + "' must exist in the document in order to apply array updates.");
                }
                continue;
            }
            applyToField(*child, BSONElement(), name, joinPath(prefix, name), out, false);
        }
    }

    // Applies `node` to one field; `existing` is EOO if the field is missing.
    void applyToField(const UpdateTreeNode& node,
                      const BSONElement& existing,
                      std::string_view name,
                      const std::string& path,
                      BSONObjBuilder& out,
                      bool insideArray) const {
        if (node.isLeaf()) {
            const ModifyResult result = node.modifier_->apply(existing, context_, path, insideArray);
            switch (result.kind) {
                case ModifyResult::kNoop:
                    if (!existing.eoo()) {
                        out.appendAs(existing, name);
                    }
                    return;
                case ModifyResult::kSet:
                    out.appendAs(result.value.firstElement(), name);
                    return;
                case ModifyResult::kRemove:
                    // Removing from an array would shift later elements, so $unset leaves a null.
                    if (insideArray) {
                        out.appendNull(name);
                    }
                    return;
            }
        }

        if (existing.eoo()) {
            if (node.createsMissingField(context_)) {
                BSONObjBuilder sub(out.subobjStart(name));
                applyToObject(BSONObj(), node, path, sub);
            }
            return;
        }
        if (existing.type() == Object) {
            BSONObjBuilder sub(out.subobjStart(name));
            applyToObject(existing.embeddedObject(), node, path, sub);
            return;
        }
        if (existing.type() == Array) {
            out.appendArray(name, applyToArray(existing, node, path));
            return;
        }
        // A scalar cannot hold sub-fields.
        if (node.createsMissingField(context_)) {
            uasserted(ErrorCodes::PathNotViable,
                      "Cannot create field '" + node.children_.begin()->first + "' in element {" + existing.toString() + "}");
        }
        out.appendAs(existing, name);
    }

    BSONObj applyToArray(const BSONElement& arrayElement, const UpdateTreeNode& node, const std::string& path) const {
        const BSONObj array = arrayElement.embeddedObject();
        std::map<std::size_t, const UpdateTreeNode*> byIndex;
        const UpdateTreeNode* allElements = nullptr;
        for (const auto& [name, child] : node.children_) {
            if (name == "$[]") {
                allElements = child.get();
                continue;
            }
            std::optional<std::size_t> index;
            if (name == "$") {
                if (context_.matchedField.empty()) {
                    failPositionalNotFound();
                }
                index = parseArrayIndex(context_.matchedField);
            } else {
                index = parseArrayIndex(name);
                if (!index) {
                    uasserted(ErrorCodes::PathNotViable,
                              "Cannot create field '" + name + "' in element {" + arrayElement.toString() + "}");
                }
            }
            uassert(ErrorCodes::ConflictingUpdateOperators,
                    "Updating the path '" + path + "' would create a conflict at '" + path + "'",
                    byIndex.emplace(*index, child.get()).second);
        }

        BSONObjBuilder out;
        std::size_t size = 0;
        for (BSONElement element : array) {
            const auto it = byIndex.find(size);
            const UpdateTreeNode* child = it != byIndex.end() ? it->second : allElements;
            const std::string indexName = std::to_string(size);
            if (child) {
                applyToField(*child, element, indexName, joinPath(path, indexName), out, true);
            } else {
                out.append(element);
            }
            ++size;
        }
        // Indexes past the end extend the array, padding the gap with nulls.
        for (auto it = byIndex.lower_bound(size); it != byIndex.end(); ++it) {
            if (!it->second->createsMissingField(context_)) {
                continue;
            }
            uassert(ErrorCodes::BadValue,
                    "can't backfill array to larger than " + std::to_string(kMaxPaddingAllowed) + " elements",
                    it->first - size <= kMaxPaddingAllowed);
            while (size < it->first) {
                out.appendNull(std::to_string(size++));
            }
            const std::string indexName = std::to_string(size++);
            applyToField(*it->second, BSONElement(), indexName, joinPath(path, indexName), out, true);
        }
        return out.obj();
    }

private:
    const ApplyContext& context_;
};

BSONObj UpdateTreeNode::apply(const BSONObj& doc, const ApplyContext& context) const {
    BSONObjBuilder out;
    UpdateApplier(context).applyToObject(doc, *this, "", out);
    return out.obj();
}

} // namespace mongo
