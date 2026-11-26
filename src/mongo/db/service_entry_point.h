#pragma once

#include "mongo/bson/bsonobj.h"
#include "mongo/db/service_context.h"
#include "mongo/rpc/op_msg.h"

namespace mongo {

// Runs one request against the server: finds the command named by the first body field, runs it
// in a fresh OperationContext and builds the reply. Failures never escape; they become
//     {ok: 0.0, errmsg: "...", code: 11000, codeName: "DuplicateKey"}
// MongoDB's equivalent is ServiceEntryPointCommon::handleRequest.
class ServiceEntryPoint {
public:
    explicit ServiceEntryPoint(ServiceContext* service) : service_(service) {}

    BSONObj handleRequest(const OpMsgRequest& request);

private:
    ServiceContext* service_;
};

} // namespace mongo
