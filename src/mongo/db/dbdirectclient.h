#pragma once

#include "mongo/client/dbclient_base.h"
#include "mongo/db/service_entry_point.h"

namespace mongo {

// A client that runs commands in the same process, straight through the ServiceEntryPoint.
// MongoDB uses DBDirectClient for server-internal work; here the shell uses it until Step 14.
class DBDirectClient : public DBClientBase {
public:
    explicit DBDirectClient(ServiceContext* service) : entryPoint_(service) {}

    BSONObj runCommand(const OpMsgRequest& request) override {
        return entryPoint_.handleRequest(request);
    }

private:
    ServiceEntryPoint entryPoint_;
};

} // namespace mongo
