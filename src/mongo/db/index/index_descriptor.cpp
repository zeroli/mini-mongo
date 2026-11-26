#include "mongo/db/index/index_descriptor.h"

#include <cmath>

#include "mongo/bson/bsonobjbuilder.h"

namespace mongo {

IndexDescriptor::IndexDescriptor(BSONObj infoObj)
    : infoObj_(std::move(infoObj)),
      name_(infoObj_["name"].str()),
      keyPattern_(infoObj_["key"].embeddedObject()),
      ordering_(Ordering::make(keyPattern_)),
      unique_(infoObj_["unique"].trueValue() || isIdIndexPattern(keyPattern_)),
      sparse_(infoObj_["sparse"].trueValue()) {
    for (const BSONElement& element : keyPattern_) {
        fieldNames_.emplace_back(element.fieldNameStringData());
    }
}

bool IndexDescriptor::isIdIndexPattern(const BSONObj& keyPattern) {
    if (keyPattern.nFields() != 1) {
        return false;
    }
    const BSONElement element = keyPattern.firstElement();
    return element.fieldNameStringData() == "_id" && element.isNumber() &&
        std::fabs(element.numberDouble()) == 1;
}

BSONObj IndexDescriptor::idIndexSpec() {
    return BSON("v" << 2 << "key" << BSON("_id" << 1) << "name" << kIdIndexName);
}

std::string IndexDescriptor::makeIndexName(const BSONObj& keyPattern) {
    std::string name;
    for (const BSONElement& element : keyPattern) {
        if (!name.empty()) {
            name += '_';
        }
        name += element.fieldNameStringData();
        name += '_';
        if (element.type() == NumberDouble && std::trunc(element.numberDouble()) == element.numberDouble()) {
            // JavaScript prints 1.0 as "1".
            name += std::to_string(element.numberLong());
        } else if (element.type() == String) {
            name += element.valueStringData();
        } else {
            name += element.toString(false);
        }
    }
    return name;
}

IndexDescriptor::Comparison IndexDescriptor::compareIndexOptions(const IndexDescriptor& other) const {
    if (keyPattern_.woCompare(other.keyPattern_) != 0) {
        return Comparison::kDifferent;
    }
    if (unique_ != other.unique_ || sparse_ != other.sparse_) {
        return Comparison::kEquivalent;
    }
    return Comparison::kIdentical;
}

} // namespace mongo
