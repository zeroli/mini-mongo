#include "mongo/client/dbclient_base.h"

#include "mongo/util/assert_util.h"

namespace mongo {

BSONObj DBClientBase::runCommandChecked(std::string_view db, const BSONObj& command) {
    BSONObj reply = runCommand(OpMsgRequest::fromDBAndBody(db, command));
    if (!reply["ok"].trueValue()) {
        const BSONElement code = reply["code"];
        uasserted(code.isNumber() ? code.numberInt() : static_cast<int>(ErrorCodes::UnknownError), reply["errmsg"].str());
    }
    return reply;
}

} // namespace mongo
