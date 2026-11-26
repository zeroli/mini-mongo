#include "mongo/db/bson/dotted_path_support.h"

#include <functional>

namespace mongo {
namespace dotted_path_support {

namespace {

bool startsWithArrayIndex(std::string_view path) {
    std::size_t digits = 0;
    while (digits < path.size() && path[digits] >= '0' && path[digits] <= '9') {
        ++digits;
    }
    return digits > 0 && (digits == path.size() || path[digits] == '.');
}

void extractAll(const BSONObj& obj,
                std::string_view path,
                const std::function<void(const BSONElement&)>& sink,
                bool expandArrayOnTrailingField,
                std::size_t depth,
                MultikeyComponents* arrayComponents) {
    const std::size_t dot = path.find('.');
    if (dot == std::string_view::npos) {
        const BSONElement element = obj.getField(path);
        if (element.eoo()) {
            return;
        }
        if (element.type() == Array && expandArrayOnTrailingField) {
            for (BSONElement item : element.embeddedObject()) {
                sink(item);
            }
            if (arrayComponents) {
                arrayComponents->insert(depth);
            }
        } else {
            sink(element);
        }
        return;
    }

    const BSONElement element = obj.getField(path.substr(0, dot));
    const std::string_view rest = path.substr(dot + 1);
    if (element.type() == Object) {
        extractAll(element.embeddedObject(), rest, sink, expandArrayOnTrailingField, depth + 1, arrayComponents);
    } else if (element.type() == Array) {
        if (startsWithArrayIndex(rest)) {
            // "a.1.b": the array's field "1" is its second element.
            extractAll(element.embeddedObject(), rest, sink, expandArrayOnTrailingField, depth + 1, arrayComponents);
        } else {
            for (BSONElement item : element.embeddedObject()) {
                if (item.isABSONObj()) {
                    extractAll(item.embeddedObject(), rest, sink, expandArrayOnTrailingField, depth + 1, arrayComponents);
                }
            }
            if (arrayComponents) {
                arrayComponents->insert(depth);
            }
        }
    }
}

} // namespace

BSONElement extractElementAtPath(const BSONObj& obj, std::string_view path) {
    const BSONElement element = obj.getField(path);
    if (!element.eoo()) {
        return element;
    }
    const std::size_t dot = path.find('.');
    if (dot == std::string_view::npos) {
        return BSONElement();
    }
    const BSONObj sub = obj.getObjectField(path.substr(0, dot));
    return sub.isEmpty() ? BSONElement() : extractElementAtPath(sub, path.substr(dot + 1));
}

BSONElement extractElementAtPathOrArrayAlongPath(const BSONObj& obj, std::string_view& path) {
    const std::size_t dot = path.find('.');
    BSONElement element;
    if (dot == std::string_view::npos) {
        element = obj.getField(path);
        path = path.substr(path.size());
    } else {
        element = obj.getField(path.substr(0, dot));
        path = path.substr(dot + 1);
    }
    if (element.eoo()) {
        return BSONElement();
    }
    if (element.type() == Array || path.empty()) {
        return element;
    }
    if (element.type() == Object) {
        return extractElementAtPathOrArrayAlongPath(element.embeddedObject(), path);
    }
    return BSONElement();
}

void extractAllElementsAlongPath(const BSONObj& obj,
                                 std::string_view path,
                                 BSONElementSet& elements,
                                 bool expandArrayOnTrailingField,
                                 MultikeyComponents* arrayComponents) {
    extractAll(obj,
               path,
               [&elements](const BSONElement& element) { elements.insert(element); },
               expandArrayOnTrailingField,
               0,
               arrayComponents);
}

void extractAllElementsAlongPath(const BSONObj& obj,
                                 std::string_view path,
                                 BSONElementMultiSet& elements,
                                 bool expandArrayOnTrailingField,
                                 MultikeyComponents* arrayComponents) {
    extractAll(obj,
               path,
               [&elements](const BSONElement& element) { elements.insert(element); },
               expandArrayOnTrailingField,
               0,
               arrayComponents);
}

} // namespace dotted_path_support
} // namespace mongo
