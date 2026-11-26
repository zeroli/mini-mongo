#include "mongo/db/catalog/index_key_validate.h"

#include <cmath>
#include <set>
#include <string>

#include "mongo/bson/bsonobjbuilder.h"

namespace mongo {
namespace index_key_validate {

namespace {

bool isKnownIndexPlugin(std::string_view name) {
    return name == "hashed" || name == "text" || name == "2d" || name == "2dsphere" || name == "columnstore";
}

Status validateKeyPatternValue(const BSONElement& value) {
    if (value.isNumber()) {
        const double number = value.numberDouble();
        if (std::isnan(number)) {
            return Status(ErrorCodes::CannotCreateIndex, "Values in the index key pattern cannot be NaN.");
        }
        if (number == 0) {
            return Status(ErrorCodes::CannotCreateIndex, "Values in the index key pattern cannot be 0.");
        }
        return Status::OK();
    }
    if (value.type() == String) {
        const std::string_view plugin = value.valueStringData();
        if (plugin.empty()) {
            return Status(ErrorCodes::CannotCreateIndex, "Values in the index key pattern cannot be empty strings");
        }
        if (isKnownIndexPlugin(plugin)) {
            return Status(ErrorCodes::NotImplemented,
                          "mini-mongo only supports ascending/descending indexes, not '" + std::string(plugin) + "'");
        }
        return Status(ErrorCodes::CannotCreateIndex, "Unknown index plugin '" + std::string(plugin) + "'");
    }
    return Status(ErrorCodes::CannotCreateIndex,
                  std::string("Values in v:2 index key pattern cannot be of type ") + typeName(value.type()) +
                      ". Only numbers > 0, numbers < 0, and strings are allowed.");
}

} // namespace

Status validateKeyPattern(const BSONObj& key) {
    if (key.isEmpty()) {
        return Status(ErrorCodes::CannotCreateIndex, "Index keys cannot be empty.");
    }
    std::set<std::string_view> seen;
    for (const BSONElement& element : key) {
        const std::string_view name = element.fieldNameStringData();
        if (!seen.insert(name).second) {
            return Status(ErrorCodes::BadValue,
                          "The field '" + std::string(name) + "' appears multiple times in the index key pattern " +
                              key.toString());
        }
        if (name.empty()) {
            return Status(ErrorCodes::CannotCreateIndex, "Index keys cannot be an empty field.");
        }
        // "a..b", ".a" and "a." contain an empty path component.
        if (name.front() == '.' || name.back() == '.' || name.find("..") != std::string_view::npos) {
            return Status(ErrorCodes::CannotCreateIndex, "Index keys cannot contain an empty field.");
        }
        if (name.front() == '$') {
            return Status(ErrorCodes::CannotCreateIndex,
                          "Index key contains an illegal field name: field name starts with '$'.");
        }
        if (Status status = validateKeyPatternValue(element); !status.isOK()) {
            return status;
        }
    }
    return Status::OK();
}

StatusWith<BSONObj> validateIndexSpec(const BSONObj& spec) {
    BSONObj key;
    std::string name;
    bool hasKey = false;
    bool hasName = false;
    bool unique = false;
    bool sparse = false;
    for (const BSONElement& element : spec) {
        const std::string_view field = element.fieldNameStringData();
        if (field == "key") {
            if (element.type() != Object) {
                return Status(ErrorCodes::TypeMismatch,
                              std::string("The field 'key' must be an object, but got ") + typeName(element.type()));
            }
            key = element.embeddedObject();
            hasKey = true;
        } else if (field == "name") {
            if (element.type() != String) {
                return Status(ErrorCodes::TypeMismatch,
                              std::string("The field 'name' must be a string, but got ") + typeName(element.type()));
            }
            name = element.str();
            hasName = true;
        } else if (field == "v") {
            if (!element.isNumber()) {
                return Status(ErrorCodes::TypeMismatch,
                              std::string("The field 'v' must be a number, but got ") + typeName(element.type()));
            }
            if (element.numberDouble() != 2) {
                return Status(ErrorCodes::CannotCreateIndex,
                              "Invalid index specification " + spec.toString() + "; cannot create an index with v=" +
                                  std::to_string(element.numberLong()));
            }
        } else if (field == "unique" || field == "sparse") {
            if (!element.isNumber() && element.type() != Bool) {
                return Status(ErrorCodes::TypeMismatch,
                              "The field '" + std::string(field) + " has value " + element.toString() +
                                  ", which is not convertible to bool");
            }
            (field == "unique" ? unique : sparse) = element.trueValue();
        } else {
            return Status(ErrorCodes::InvalidIndexSpecificationOption,
                          "The field '" + std::string(field) +
                              "' is not valid for an index specification. Specification: " + spec.toString());
        }
    }
    if (!hasKey) {
        return Status(ErrorCodes::FailedToParse, "The 'key' field is a required property of an index specification");
    }
    if (!hasName) {
        return Status(ErrorCodes::FailedToParse, "The 'name' field is a required property of an index specification");
    }
    if (name.empty()) {
        return Status(ErrorCodes::CannotCreateIndex, "index name cannot be empty");
    }
    if (Status status = validateKeyPattern(key); !status.isOK()) {
        return status;
    }

    BSONObjBuilder normalized;
    normalized.append("v", 2);
    normalized.append("key", key);
    normalized.append("name", name);
    if (unique) {
        normalized.append("unique", true);
    }
    if (sparse) {
        normalized.append("sparse", true);
    }
    return normalized.obj();
}

} // namespace index_key_validate
} // namespace mongo
