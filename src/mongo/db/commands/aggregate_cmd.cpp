#include <cstdlib>

#include "mongo/bson/bsonmisc.h"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/bson/dotted_path_support.h"
#include "mongo/db/commands.h"
#include "mongo/db/commands/command_groups.h"
#include "mongo/db/dbhelpers.h"
#include "mongo/db/pipeline/pipeline.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

using command_helpers::checkKnownFields;

void runAggregateCommand(OperationContext* opCtx, const OpMsgRequest& request, BSONObjBuilder& result) {
    const BSONObj& body = request.body;
    checkKnownFields("aggregate", body, {"pipeline", "cursor", "explain", "allowDiskUse"});
    const NamespaceString nss = command_helpers::parseNsCollectionRequired(request.getDatabase(), body);
    const BSONElement pipeline = body["pipeline"];
    uassert(40414, "BSON field 'aggregate.pipeline' is missing but a required field", !pipeline.eoo());
    if (body["explain"].trueValue()) {
        result.append(uassertStatusOK(explainAggregate(opCtx, nss, pipeline))["stages"]);
        return;
    }
    uassert(ErrorCodes::FailedToParse,
            "The 'cursor' option is required, except for aggregate with the explain argument",
            body["cursor"].type() == Object);
    // Everything comes back in the first batch; MongoDB would park a cursor for the rest.
    command_helpers::appendCursorResponse(result, 0, nss.ns(), uassertStatusOK(runAggregate(opCtx, nss, pipeline)), true);
}

long long optionalCount(const BSONObj& body, const char* name) {
    const BSONElement value = body[name];
    if (value.eoo()) {
        return 0;
    }
    uassert(ErrorCodes::TypeMismatch, std::string("BSON field 'count.") + name + "' must be a number", value.isNumber());
    return value.numberLong();
}

// {count: "c", query: {...}, skip: n, limit: n} runs as [$match, $skip, $limit, $group].
void runCountCommand(OperationContext* opCtx, const OpMsgRequest& request, BSONObjBuilder& result) {
    const BSONObj& body = request.body;
    checkKnownFields("count", body, {"query", "skip", "limit", "hint"});
    const NamespaceString nss = command_helpers::parseNsCollectionRequired(request.getDatabase(), body);
    const BSONElement query = body["query"];
    uassert(ErrorCodes::TypeMismatch, "BSON field 'count.query' must be an object", query.eoo() || query.type() == Object);
    const long long skip = optionalCount(body, "skip");
    uassert(ErrorCodes::BadValue, "skip value is negative in count query", skip >= 0);
    // As in MongoDB, a negative limit means the same as a positive one.
    const long long limit = std::llabs(optionalCount(body, "limit"));

    BSONArrayBuilder stages;
    stages.append(BSON("$match" << (query.eoo() ? BSONObj() : query.embeddedObject())));
    if (skip > 0) {
        stages.append(BSON("$skip" << skip));
    }
    if (limit > 0) {
        stages.append(BSON("$limit" << limit));
    }
    stages.append(BSON("$group" << BSON("_id" << BSONNULL << "n" << BSON("$sum" << 1))));
    BSONObjBuilder wrapper;
    wrapper.appendArray("pipeline", stages.arr());
    const BSONObj pipeline = wrapper.obj();
    const auto results = uassertStatusOK(runAggregate(opCtx, nss, pipeline.firstElement()));
    result.append("n", results.empty() ? 0 : results.front()["n"].numberInt());
}

// {distinct: "c", key: "a.b", query: {...}}: the distinct values at the path; arrays contribute
// their elements.
void runDistinctCommand(OperationContext* opCtx, const OpMsgRequest& request, BSONObjBuilder& result) {
    const BSONObj& body = request.body;
    checkKnownFields("distinct", body, {"key", "query"});
    const NamespaceString nss = command_helpers::parseNsCollectionRequired(request.getDatabase(), body);
    const BSONElement key = body["key"];
    uassert(40414, "BSON field 'distinct.key' is missing but a required field", !key.eoo());
    uassert(ErrorCodes::TypeMismatch, "BSON field 'distinct.key' must be a string", key.type() == String);
    const BSONElement query = body["query"];
    uassert(ErrorCodes::TypeMismatch, "BSON field 'distinct.query' must be an object",
            query.eoo() || query.type() == Object || query.type() == jstNULL);

    const std::vector<BSONObj> docs = uassertStatusOK(
        Helpers::find(opCtx, nss, query.type() == Object ? query.embeddedObject() : BSONObj(), 0));
    BSONElementSet values;
    for (const BSONObj& doc : docs) {
        dotted_path_support::extractAllElementsAlongPath(doc, key.valueStringData(), values);
    }
    BSONArrayBuilder array(result.subarrayStart("values"));
    for (const BSONElement& value : values) {
        array.append(value);
    }
}

} // namespace

void registerAggregateCommands(CommandRegistry& registry) {
    registry.add("aggregate", "run an aggregation pipeline", runAggregateCommand);
    registry.add("count", "count the documents matching a query", runCountCommand);
    registry.add("distinct", "the distinct values of a field", runDistinctCommand);
}

} // namespace mongo
