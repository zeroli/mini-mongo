#include "mongo/db/matcher/path.h"

#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

struct Walk {
    const FieldRef& path;
    bool traverseLeafArray;
    const PathVisitor& visit;

    // `element` is the value of path part `index`.
    bool element(const BSONElement& value, std::size_t index, std::string_view offset) const {
        const bool isLast = index + 1 == path.numParts();
        if (value.type() != Array) {
            if (isLast) {
                return visit(value, offset);
            }
            if (value.type() == Object) {
                return document(value.embeddedObject(), index + 1, offset);
            }
            // A scalar cannot have sub-fields, so the rest of the path is missing.
            return visit(BSONElement(), offset);
        }

        const BSONObj array = value.embeddedObject();
        if (isLast) {
            if (traverseLeafArray) {
                for (BSONElement item : array) {
                    if (visit(item, offset.empty() ? item.fieldNameStringData() : offset)) {
                        return true;
                    }
                }
            }
            return visit(value, offset);
        }

        const std::string_view nextPart = path.getPart(index + 1);
        const bool nextIsLast = index + 2 == path.numParts();
        for (BSONElement item : array) {
            // The outermost implicitly traversed array decides the offset.
            const std::string_view itemOffset = offset.empty() ? item.fieldNameStringData() : offset;
            if (item.type() == Object && document(item.embeddedObject(), index + 1, itemOffset)) {
                return true;
            }
            if (item.fieldNameStringData() != nextPart) {
                continue;
            }
            // Positional access such as "a.0": an explicit index, so the offset is not updated.
            if (nextIsLast) {
                if (visit(item, offset)) {
                    return true;
                }
            } else if (item.type() == Object) {
                if (document(item.embeddedObject(), index + 2, offset)) {
                    return true;
                }
            } else if (item.type() == Array) {
                if (element(item, index + 1, offset)) {
                    return true;
                }
            }
        }
        return false;
    }

    // Looks up path part `index` in `obj`.
    bool document(const BSONObj& obj, std::size_t index, std::string_view offset) const {
        const BSONElement value = obj.getField(path.getPart(index));
        if (value.eoo()) {
            return visit(value, offset);
        }
        return element(value, index, offset);
    }
};

} // namespace

bool traversePath(const BSONObj& doc, const FieldRef& path, bool traverseLeafArray, const PathVisitor& visit) {
    invariant(path.numParts() > 0);
    return Walk{path, traverseLeafArray, visit}.document(doc, 0, std::string_view());
}

} // namespace mongo
