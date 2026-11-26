#include "mongo/db/ops/insert.h"

#include "mongo/bson/bsonobjbuilder.h"

namespace mongo {

namespace {

Status validateIdObject(const BSONObj& obj) {
    for (BSONElement element : obj) {
        if (element.fieldNameStringData().substr(0, 1) == "$") {
            return Status(ErrorCodes::DollarPrefixedFieldName,
                          "_id fields may not contain '$'-prefixed fields: " +
                              std::string(element.fieldNameStringData()) + " is not valid for storage.");
        }
        if (element.type() == Object) {
            if (Status status = validateIdObject(element.embeddedObject()); !status.isOK()) {
                return status;
            }
        }
    }
    return Status::OK();
}

Status validateIdField(const BSONElement& id) {
    switch (id.type()) {
        case RegEx:
        case Array:
        case Undefined:
            return Status(ErrorCodes::InvalidIdField,
                          std::string("The '_id' value cannot be of type ") + typeName(id.type()));
        case Object:
            return validateIdObject(id.embeddedObject());
        default:
            return Status::OK();
    }
}

} // namespace

StatusWith<BSONObj> fixDocumentForInsert(const BSONObj& doc) {
    if (doc.objsize() > kBSONObjMaxUserSize) {
        return Status(ErrorCodes::BadValue,
                      "object to insert too large. size in bytes: " + std::to_string(doc.objsize()) +
                          ", max size: " + std::to_string(kBSONObjMaxUserSize));
    }

    bool hadId = false;
    bool firstElementIsId = false;
    bool isFirstElement = true;
    for (BSONElement element : doc) {
        if (element.fieldNameStringData() == "_id") {
            if (hadId) {
                return Status(ErrorCodes::BadValue, "can't have multiple _id fields in one document");
            }
            if (Status status = validateIdField(element); !status.isOK()) {
                return status;
            }
            hadId = true;
            firstElementIsId = isFirstElement;
        }
        isFirstElement = false;
    }
    if (firstElementIsId) {
        return doc;
    }

    // Rebuild with _id first so that it is cheap to find, as every _id lookup relies on that.
    BSONObjBuilder builder;
    if (hadId) {
        builder.append(doc["_id"]);
    } else {
        builder.genOID();
    }
    for (BSONElement element : doc) {
        if (element.fieldNameStringData() != "_id") {
            builder.append(element);
        }
    }
    return builder.obj();
}

Status userAllowedCreateNS(const NamespaceString& nss) {
    if (!nss.isValid() || !NamespaceString::validCollectionName(nss.coll())) {
        return Status(ErrorCodes::InvalidNamespace, "Invalid namespace specified '" + nss.ns() + "'");
    }
    if (nss.isSystem()) {
        return Status(ErrorCodes::InvalidNamespace, "Invalid system namespace: " + nss.ns());
    }
    if (nss.ns().size() > NamespaceString::kMaxNsCollectionLength) {
        return Status(ErrorCodes::InvalidNamespace,
                      "Fully qualified namespace is too long. Namespace: " + nss.ns() + " Max: 255");
    }
    return Status::OK();
}

} // namespace mongo
