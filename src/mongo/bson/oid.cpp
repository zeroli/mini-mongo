#include "mongo/bson/oid.h"

#include <atomic>
#include <cstring>
#include <ctime>
#include <functional>
#include <mutex>
#include <ostream>
#include <random>

#include "mongo/util/hex.h"

namespace mongo {

namespace {

constexpr int kInstanceUniqueOffset = OID::kTimestampSize;
constexpr int kIncrementOffset = kInstanceUniqueOffset + OID::kInstanceUniqueSize;

std::uint64_t randomSeed() {
    std::random_device device;
    return (static_cast<std::uint64_t>(device()) << 32) ^ device();
}

// Function-local statics avoid depending on static initialization order across files.
std::atomic<std::uint32_t>& counter() {
    static std::atomic<std::uint32_t> value{static_cast<std::uint32_t>(randomSeed())};
    return value;
}

struct InstanceUnique {
    std::mutex mutex;
    unsigned char bytes[OID::kInstanceUniqueSize];

    InstanceUnique() {
        regenerate();
    }

    void regenerate() {
        std::mt19937_64 engine(randomSeed());
        const std::uint64_t random = engine();
        std::lock_guard<std::mutex> lock(mutex);
        std::memcpy(bytes, &random, OID::kInstanceUniqueSize);
    }

    void copyTo(unsigned char* destination) {
        std::lock_guard<std::mutex> lock(mutex);
        std::memcpy(destination, bytes, OID::kInstanceUniqueSize);
    }
};

InstanceUnique& instanceUnique() {
    static InstanceUnique value;
    return value;
}

} // namespace

OID OID::gen() {
    OID oid;
    oid.setTimestamp(static_cast<std::uint32_t>(std::time(nullptr)));
    instanceUnique().copyTo(oid.data_ + kInstanceUniqueOffset);
    // Only the low 24 bits are stored; wrapping around is fine.
    const std::uint32_t increment = counter().fetch_add(1);
    oid.data_[kIncrementOffset] = static_cast<unsigned char>(increment >> 16);
    oid.data_[kIncrementOffset + 1] = static_cast<unsigned char>(increment >> 8);
    oid.data_[kIncrementOffset + 2] = static_cast<unsigned char>(increment);
    return oid;
}

StatusWith<OID> OID::parse(std::string_view hex) {
    if (hex.size() != 2 * kOIDSize) {
        return Status(ErrorCodes::BadValue,
                      "Invalid string length for parsing to OID, expected 24 but found " +
                          std::to_string(hex.size()));
    }
    auto bytes = hexblob::decode(hex);
    if (!bytes.isOK()) {
        return Status(ErrorCodes::BadValue, "Invalid character found in hex string: " + std::string(hex));
    }
    return from(bytes.getValue().data());
}

OID OID::createFromString(std::string_view hex) {
    return uassertStatusOK(parse(hex));
}

OID OID::from(const void* bytes) {
    OID oid;
    std::memcpy(oid.data_, bytes, kOIDSize);
    return oid;
}

OID OID::minForDate(Date_t date) {
    OID oid;
    oid.setTimestamp(static_cast<std::uint32_t>(date.toMillisSinceEpoch() / 1000));
    return oid;
}

OID OID::maxForDate(Date_t date) {
    OID oid = minForDate(date);
    std::memset(oid.data_ + kInstanceUniqueOffset, 0xFF, kInstanceUniqueSize + kIncrementSize);
    return oid;
}

void OID::regenMachineId() {
    instanceUnique().regenerate();
}

void OID::setTimestamp(std::uint32_t seconds) {
    data_[0] = static_cast<unsigned char>(seconds >> 24);
    data_[1] = static_cast<unsigned char>(seconds >> 16);
    data_[2] = static_cast<unsigned char>(seconds >> 8);
    data_[3] = static_cast<unsigned char>(seconds);
}

std::uint32_t OID::getTimestamp() const {
    return (static_cast<std::uint32_t>(data_[0]) << 24) | (static_cast<std::uint32_t>(data_[1]) << 16) |
        (static_cast<std::uint32_t>(data_[2]) << 8) | data_[3];
}

Date_t OID::asDateT() const {
    return Date_t::fromMillisSinceEpoch(static_cast<long long>(getTimestamp()) * 1000);
}

std::string OID::toString() const {
    return hexblob::encodeLower(data_, kOIDSize);
}

int OID::compare(const OID& other) const {
    return std::memcmp(data_, other.data_, kOIDSize);
}

std::size_t OID::Hasher::operator()(const OID& oid) const {
    return std::hash<std::string_view>()(std::string_view(oid.view(), kOIDSize));
}

std::ostream& operator<<(std::ostream& stream, const OID& oid) {
    return stream << oid.toString();
}

} // namespace mongo
