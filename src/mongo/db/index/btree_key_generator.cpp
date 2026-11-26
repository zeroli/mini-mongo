#include "mongo/db/index/btree_key_generator.h"

#include <algorithm>
#include <optional>
#include <set>

#include "mongo/bson/bsonmisc.h"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

const BSONElement& nullElement() {
    static const BSONObj obj = BSON("" << BSONNULL);
    static const BSONElement element = obj.firstElement();
    return element;
}

const BSONElement& undefinedElement() {
    static const BSONObj obj = BSON("" << BSONUndefined);
    static const BSONElement element = obj.firstElement();
    return element;
}

std::size_t numParts(std::string_view path) {
    return path.empty() ? 0 : static_cast<std::size_t>(std::count(path.begin(), path.end(), '.')) + 1;
}

} // namespace

BtreeKeyGenerator::BtreeKeyGenerator(std::vector<std::string> fieldNames, bool isSparse)
    : fieldNames_(std::move(fieldNames)), isSparse_(isSparse) {
    for (const std::string& name : fieldNames_) {
        pathLengths_.push_back(numParts(name));
    }
}

void BtreeKeyGenerator::getKeys(const BSONObj& doc,
                                std::vector<BSONObj>* keys,
                                MultikeyPaths* multikeyPaths) const {
    if (multikeyPaths) {
        multikeyPaths->assign(fieldNames_.size(), MultikeyComponents());
    }
    getKeysWithArray(std::vector<std::string_view>(fieldNames_.begin(), fieldNames_.end()),
                     std::vector<BSONElement>(fieldNames_.size()),
                     doc,
                     0,
                     keys,
                     multikeyPaths);
}

// `fieldNames` holds what is left of each path below `obj`; an empty name means the field's value
// is already decided and sits in `fixed`. Each call walks every remaining path until it ends or
// reaches an array, then recurses once per array element.
void BtreeKeyGenerator::getKeysWithArray(std::vector<std::string_view> fieldNames,
                                         std::vector<BSONElement> fixed,
                                         const BSONObj& obj,
                                         std::size_t numNotFound,
                                         std::vector<BSONObj>* keys,
                                         MultikeyPaths* multikeyPaths) const {
    const std::size_t numFields = fieldNames.size();
    BSONElement arrayElement;
    // Fields whose path goes through `arrayElement`.
    std::set<std::size_t> arrayFields;

    for (std::size_t i = 0; i < numFields; ++i) {
        if (fieldNames[i].empty()) {
            continue;
        }
        const BSONElement element = dotted_path_support::extractElementAtPathOrArrayAlongPath(obj, fieldNames[i]);
        if (element.eoo()) {
            fixed[i] = nullElement();
            fieldNames[i] = std::string_view();
            ++numNotFound;
        } else if (element.type() == Array) {
            arrayFields.insert(i);
            if (arrayElement.eoo()) {
                arrayElement = element;
            } else if (element.rawdata() != arrayElement.rawdata()) {
                // Expanding two different arrays would need their cross product.
                uasserted(ErrorCodes::CannotIndexParallelArrays,
                          "cannot index parallel arrays [" + std::string(element.fieldNameStringData()) + "] [" +
                              std::string(arrayElement.fieldNameStringData()) + "]");
            }
        } else {
            fixed[i] = element;
        }
    }

    if (arrayElement.eoo()) {
        if (isSparse_ && numNotFound == numFields) {
            return;
        }
        BSONObjBuilder key;
        for (const BSONElement& element : fixed) {
            key.appendAs(element, "");
        }
        keys->push_back(key.obj());
        return;
    }

    // Which path component of each field went through the array.
    std::vector<std::optional<std::size_t>> arrayComponents(numFields);
    for (const std::size_t i : arrayFields) {
        arrayComponents[i] = pathLengths_[i] - numParts(fieldNames[i]) - 1;
    }
    if (multikeyPaths) {
        for (std::size_t i = 0; i < numFields; ++i) {
            if (arrayComponents[i]) {
                (*multikeyPaths)[i].insert(*arrayComponents[i]);
            }
        }
    }

    const auto expand = [&](const BSONElement& item) {
        std::vector<BSONElement> itemFixed = fixed;
        for (const std::size_t i : arrayFields) {
            // A path ending at the array takes the element itself as its value.
            if (fieldNames[i].empty()) {
                itemFixed[i] = item;
            }
        }
        getKeysWithArray(fieldNames,
                         std::move(itemFixed),
                         item.type() == Object ? item.embeddedObject() : BSONObj(),
                         numNotFound,
                         keys,
                         multikeyPaths);
    };

    const BSONObj array = arrayElement.embeddedObject();
    if (array.isEmpty()) {
        // An empty array is indexed as undefined, so {a: []} can still be found by {a: []}.
        expand(undefinedElement());
        return;
    }
    for (const BSONElement& item : array) {
        expand(item);
    }
}

} // namespace mongo
