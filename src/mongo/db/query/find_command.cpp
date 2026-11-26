#include "mongo/db/query/find_command.h"

#include <cmath>

#include "mongo/bson/bsonobjbuilder.h"

namespace mongo {

namespace {

Status readObject(const BSONElement& element, BSONObj& out) {
    if (element.type() != Object) {
        return Status(ErrorCodes::TypeMismatch,
                      "BSON field 'FindCommandRequest." + std::string(element.fieldNameStringData()) +
                          "' is the wrong type '" + typeName(element.type()) + "', expected type 'object'");
    }
    out = element.embeddedObject();
    return Status::OK();
}

Status readInteger(const BSONElement& element, long long& out) {
    if (!element.isNumber() || element.numberDouble() != std::floor(element.numberDouble())) {
        return Status(ErrorCodes::TypeMismatch,
                      "BSON field 'FindCommandRequest." + std::string(element.fieldNameStringData()) +
                          "' must be an integer");
    }
    out = element.numberLong();
    return Status::OK();
}

} // namespace

StatusWith<FindCommandRequest> FindCommandRequest::parse(std::string_view db, const BSONObj& command) {
    FindCommandRequest request;
    const BSONElement find = command.firstElement();
    if (find.fieldNameStringData() != "find" || find.type() != String) {
        return Status(ErrorCodes::BadValue, "find command requires a collection name as a string");
    }
    request.nss = NamespaceString(db, find.valueStringData());

    bool first = true;
    for (BSONElement element : command) {
        if (first) {
            first = false;
            continue;
        }
        const std::string_view name = element.fieldNameStringData();
        Status status = Status::OK();
        long long value = 0;
        if (name == "filter") {
            status = readObject(element, request.filter);
        } else if (name == "projection") {
            status = readObject(element, request.projection);
        } else if (name == "sort") {
            status = readObject(element, request.sort);
        } else if (name == "skip") {
            status = readInteger(element, request.skip);
        } else if (name == "limit") {
            status = readInteger(element, value);
            request.limit = value;
        } else if (name == "batchSize") {
            status = readInteger(element, value);
            request.batchSize = value;
        } else if (name == "singleBatch") {
            request.singleBatch = element.trueValue();
        } else if (name == "hint") {
            if (element.type() == String) {
                request.hint = BSON("$hint" << element.valueStringData());
            } else {
                status = readObject(element, request.hint);
            }
        } else if (name == "$db" || name == "lsid" || name == "comment") {
            // Generic command arguments, handled by the command layer.
        } else {
            status = Status(static_cast<ErrorCodes::Error>(40415),
                            "BSON field 'FindCommandRequest." + std::string(name) + "' is an unknown field.");
        }
        if (!status.isOK()) {
            return status;
        }
    }
    if (Status status = request.validate(); !status.isOK()) {
        return status;
    }
    return request;
}

Status FindCommandRequest::validate() {
    if (skip < 0) {
        return Status(static_cast<ErrorCodes::Error>(51024), "BSON field 'skip' value must be >= 0, actual value '" +
                                                                 std::to_string(skip) + "'");
    }
    if (limit && *limit < 0) {
        return Status(static_cast<ErrorCodes::Error>(51024), "BSON field 'limit' value must be >= 0, actual value '" +
                                                                 std::to_string(*limit) + "'");
    }
    if (batchSize && *batchSize < 0) {
        return Status(static_cast<ErrorCodes::Error>(51024),
                      "BSON field 'batchSize' value must be >= 0, actual value '" + std::to_string(*batchSize) + "'");
    }
    // A limit of 0 means "no limit".
    if (limit && *limit == 0) {
        limit.reset();
    }
    filter = filter.getOwned();
    projection = projection.getOwned();
    sort = sort.getOwned();
    hint = hint.getOwned();
    return Status::OK();
}

} // namespace mongo
