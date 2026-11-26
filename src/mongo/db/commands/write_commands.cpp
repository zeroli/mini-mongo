#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/commands.h"
#include "mongo/db/commands/command_groups.h"
#include "mongo/db/dbhelpers.h"
#include "mongo/db/ops/write_ops.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

using command_helpers::checkKnownFields;

// Collects per-statement failures. A write command succeeds (ok: 1) even if statements fail; the
// failures are listed in writeErrors with the index of the statement.
class WriteErrors {
public:
    void add(std::size_t index, const Status& status) {
        BSONObjBuilder error;
        error.append("index", static_cast<int>(index));
        error.append("code", static_cast<int>(status.code()));
        error.append("errmsg", status.reason());
        errors_.push_back(error.obj());
    }

    bool empty() const {
        return errors_.empty();
    }

    void appendTo(BSONObjBuilder& result) const {
        if (errors_.empty()) {
            return;
        }
        BSONArrayBuilder array(result.subarrayStart("writeErrors"));
        for (const BSONObj& error : errors_) {
            array.append(error);
        }
    }

private:
    std::vector<BSONObj> errors_;
};

bool parseOrdered(const BSONObj& body) {
    const BSONElement ordered = body["ordered"];
    return ordered.eoo() || ordered.trueValue();
}

void runInsertCommand(OperationContext* opCtx, const OpMsgRequest& request, BSONObjBuilder& result) {
    checkKnownFields("insert", request.body, {"documents", "ordered", "bypassDocumentValidation"});
    const NamespaceString nss = command_helpers::parseNsCollectionRequired(request.getDatabase(), request.body);
    command_helpers::checkCanWrite(opCtx, nss);
    const std::vector<BSONObj> documents = request.getObjects("insert", "documents", true);
    const bool ordered = parseOrdered(request.body);

    long long inserted = 0;
    WriteErrors errors;
    for (std::size_t i = 0; i < documents.size(); ++i) {
        // Each document is its own unit of work: earlier inserts stay when a later one fails.
        auto status = Helpers::insert(opCtx, nss, documents[i]);
        if (status.isOK()) {
            ++inserted;
            continue;
        }
        errors.add(i, status.getStatus());
        if (ordered) {
            break;
        }
    }
    result.append("n", inserted);
    errors.appendTo(result);
}

void runUpdateCommand(OperationContext* opCtx, const OpMsgRequest& request, BSONObjBuilder& result) {
    checkKnownFields("update", request.body, {"updates", "ordered", "bypassDocumentValidation"});
    const NamespaceString nss = command_helpers::parseNsCollectionRequired(request.getDatabase(), request.body);
    command_helpers::checkCanWrite(opCtx, nss);
    const std::vector<BSONObj> updates = request.getObjects("update", "updates", true);
    const bool ordered = parseOrdered(request.body);

    long long matched = 0;
    long long modified = 0;
    std::vector<BSONObj> upserted;
    WriteErrors errors;
    for (std::size_t i = 0; i < updates.size(); ++i) {
        const BSONObj& entry = updates[i];
        Status status = Status::OK();
        try {
            for (const BSONElement& field : entry) {
                const std::string_view name = field.fieldNameStringData();
                uassert(40415, "BSON field 'UpdateOpEntry." + std::string(name) + "' is an unknown field.",
                        name == "q" || name == "u" || name == "upsert" || name == "multi");
            }
            uassert(40414, "BSON field 'UpdateOpEntry.q' is missing but a required field", entry["q"].type() == Object);
            const BSONElement update = entry["u"];
            uassert(40414, "BSON field 'UpdateOpEntry.u' is missing but a required field", !update.eoo());
            uassert(ErrorCodes::NotImplemented, "mini-mongo does not support pipeline-style updates",
                    update.type() != Array);
            uassert(ErrorCodes::TypeMismatch, "BSON field 'UpdateOpEntry.u' must be an object", update.type() == Object);

            UpdateRequest updateRequest;
            updateRequest.nss = nss;
            updateRequest.query = entry["q"].embeddedObject();
            updateRequest.update = update.embeddedObject();
            updateRequest.multi = entry["multi"].trueValue();
            updateRequest.upsert = entry["upsert"].trueValue();
            const UpdateResult outcome = uassertStatusOK(performUpdate(opCtx, updateRequest));
            matched += outcome.numMatched;
            modified += outcome.numModified;
            if (outcome.upsertedId) {
                BSONObjBuilder upsert;
                upsert.append("index", static_cast<int>(i));
                upsert.appendAs(outcome.upsertedId->firstElement(), "_id");
                upserted.push_back(upsert.obj());
            }
        } catch (const DBException& exception) {
            status = exception.toStatus();
        }
        if (!status.isOK()) {
            errors.add(i, status);
            if (ordered) {
                break;
            }
        }
    }
    // n counts matched and upserted documents.
    result.append("n", matched + static_cast<long long>(upserted.size()));
    result.append("nModified", modified);
    if (!upserted.empty()) {
        BSONArrayBuilder array(result.subarrayStart("upserted"));
        for (const BSONObj& upsert : upserted) {
            array.append(upsert);
        }
    }
    errors.appendTo(result);
}

void runDeleteCommand(OperationContext* opCtx, const OpMsgRequest& request, BSONObjBuilder& result) {
    checkKnownFields("delete", request.body, {"deletes", "ordered"});
    const NamespaceString nss = command_helpers::parseNsCollectionRequired(request.getDatabase(), request.body);
    command_helpers::checkCanWrite(opCtx, nss);
    const std::vector<BSONObj> deletes = request.getObjects("delete", "deletes", true);
    const bool ordered = parseOrdered(request.body);

    long long deleted = 0;
    WriteErrors errors;
    for (std::size_t i = 0; i < deletes.size(); ++i) {
        const BSONObj& entry = deletes[i];
        Status status = Status::OK();
        try {
            for (const BSONElement& field : entry) {
                const std::string_view name = field.fieldNameStringData();
                uassert(40415, "BSON field 'DeleteOpEntry." + std::string(name) + "' is an unknown field.",
                        name == "q" || name == "limit");
            }
            uassert(40414, "BSON field 'DeleteOpEntry.q' is missing but a required field", entry["q"].type() == Object);
            const BSONElement limit = entry["limit"];
            uassert(40414, "BSON field 'DeleteOpEntry.limit' is missing but a required field", !limit.eoo());
            uassert(ErrorCodes::FailedToParse,
                    "The limit field in delete objects must be 0 or 1. Got " + limit.toString(false),
                    limit.isNumber() && (limit.numberLong() == 0 || limit.numberLong() == 1));
            deleted += uassertStatusOK(
                performDelete(opCtx, DeleteRequest{nss, entry["q"].embeddedObject(), limit.numberLong() == 0}));
        } catch (const DBException& exception) {
            status = exception.toStatus();
        }
        if (!status.isOK()) {
            errors.add(i, status);
            if (ordered) {
                break;
            }
        }
    }
    result.append("n", deleted);
    errors.appendTo(result);
}

} // namespace

void registerWriteCommands(CommandRegistry& registry) {
    registry.add("insert", "insert documents", runInsertCommand);
    registry.add("update", "update documents", runUpdateCommand);
    registry.add("delete", "delete documents", runDeleteCommand);
}

} // namespace mongo
