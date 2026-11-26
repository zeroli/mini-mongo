#include "mongo/rpc/op_msg.h"

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/util/assert_util.h"

namespace mongo {

OpMsgRequest OpMsgRequest::fromDBAndBody(std::string_view db, const BSONObj& body) {
    BSONObjBuilder builder;
    for (const BSONElement& element : body) {
        if (element.fieldNameStringData() != "$db") {
            builder.append(element);
        }
    }
    builder.append("$db", db);
    OpMsgRequest request;
    request.body = builder.obj();
    return request;
}

std::string OpMsgRequest::getDatabase() const {
    const BSONElement db = body["$db"];
    uassert(40571, "OP_MSG requests require a $db argument", db.type() == String);
    return db.str();
}

std::string_view OpMsgRequest::getCommandName() const {
    uassert(ErrorCodes::FailedToParse, "Empty command object", !body.isEmpty());
    return body.firstElement().fieldNameStringData();
}

std::vector<BSONObj> OpMsgRequest::getObjects(std::string_view commandName, std::string_view name, bool required) const {
    const std::string field = std::string(commandName) + "." + std::string(name);
    const BSONElement inBody = body.getField(name);
    for (const DocumentSequence& sequence : sequences) {
        if (sequence.name == name) {
            uassert(40413, "Duplicate field '" + field + "'", inBody.eoo());
            return sequence.objs;
        }
    }
    std::vector<BSONObj> objs;
    if (inBody.eoo()) {
        uassert(40414, "BSON field '" + field + "' is missing but a required field", !required);
        return objs;
    }
    uassert(ErrorCodes::TypeMismatch,
            "BSON field '" + field + "' is the wrong type '" + typeName(inBody.type()) + "', expected type 'array'",
            inBody.type() == Array);
    for (const BSONElement& element : inBody.embeddedObject()) {
        uassert(ErrorCodes::TypeMismatch,
                "BSON field '" + field + "' must be an array of objects, found " + typeName(element.type()),
                element.type() == Object);
        objs.push_back(element.embeddedObject());
    }
    return objs;
}

} // namespace mongo
