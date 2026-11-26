#include "mongo/rpc/message.h"

#include "mongo/base/data_view.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

constexpr std::size_t kLengthOffset = 0;
constexpr std::size_t kRequestIdOffset = 4;
constexpr std::size_t kResponseToOffset = 8;
constexpr std::size_t kOpCodeOffset = 12;

} // namespace

std::int32_t Message::messageLength() const {
    return ConstDataView(data_.data()).read<std::int32_t>(kLengthOffset);
}

std::int32_t Message::requestId() const {
    return ConstDataView(data_.data()).read<std::int32_t>(kRequestIdOffset);
}

std::int32_t Message::responseTo() const {
    return ConstDataView(data_.data()).read<std::int32_t>(kResponseToOffset);
}

std::int32_t Message::opCode() const {
    return ConstDataView(data_.data()).read<std::int32_t>(kOpCodeOffset);
}

void Message::setRequestId(std::int32_t id) {
    DataView(data_.data()).write<std::int32_t>(id, kRequestIdOffset);
}

void Message::setResponseTo(std::int32_t id) {
    DataView(data_.data()).write<std::int32_t>(id, kResponseToOffset);
}

Message Message::make(std::int32_t opCode, std::string_view body) {
    std::string data(kHeaderSize, '\0');
    data.append(body);
    DataView view(data.data());
    view.write<std::int32_t>(static_cast<std::int32_t>(data.size()), kLengthOffset);
    view.write<std::int32_t>(opCode, kOpCodeOffset);
    return Message(std::move(data));
}

} // namespace mongo
