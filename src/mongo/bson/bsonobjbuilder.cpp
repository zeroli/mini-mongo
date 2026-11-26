#include "mongo/bson/bsonobjbuilder.h"

#include "mongo/base/data_view.h"
#include "mongo/util/assert_util.h"

namespace mongo {

BSONObjBuilder::BSONObjBuilder()
    : ownedBuffer_(std::make_unique<BufBuilder>()), buf_(*ownedBuffer_), offset_(0) {
    buf_.skip(sizeof(int));
    buf_.reserveBytes(1);
}

BSONObjBuilder::BSONObjBuilder(BufBuilder& parentBuffer)
    : buf_(parentBuffer), offset_(parentBuffer.len()) {
    buf_.skip(sizeof(int));
    buf_.reserveBytes(1);
}

BSONObjBuilder::~BSONObjBuilder() {
    // An owned buffer dies with us, so finishing it would be wasted work.
    if (!ownedBuffer_ && !doneCalled_) {
        finish();
    }
}

void BSONObjBuilder::appendHeader(BSONType type, std::string_view fieldName) {
    invariant(!doneCalled_);
    uassert(ErrorCodes::BadValue,
            "BSON field names cannot contain null bytes",
            fieldName.find('\0') == std::string_view::npos);
    buf_.appendNum(static_cast<char>(type));
    buf_.appendStr(fieldName);
}

BSONObjBuilder& BSONObjBuilder::append(std::string_view fieldName, double value) {
    appendHeader(NumberDouble, fieldName);
    buf_.appendNum(value);
    return *this;
}

BSONObjBuilder& BSONObjBuilder::append(std::string_view fieldName, int value) {
    appendHeader(NumberInt, fieldName);
    buf_.appendNum(value);
    return *this;
}

BSONObjBuilder& BSONObjBuilder::append(std::string_view fieldName, long long value) {
    appendHeader(NumberLong, fieldName);
    buf_.appendNum(value);
    return *this;
}

BSONObjBuilder& BSONObjBuilder::append(std::string_view fieldName, bool value) {
    appendHeader(Bool, fieldName);
    buf_.appendNum(static_cast<char>(value ? 1 : 0));
    return *this;
}

BSONObjBuilder& BSONObjBuilder::append(std::string_view fieldName, const char* value) {
    return append(fieldName, std::string_view(value));
}

BSONObjBuilder& BSONObjBuilder::append(std::string_view fieldName, std::string_view value) {
    appendHeader(String, fieldName);
    // Strings are length-prefixed (length includes the NUL), so they may contain embedded NULs.
    buf_.appendNum(static_cast<int>(value.size() + 1));
    buf_.appendStr(value);
    return *this;
}

BSONObjBuilder& BSONObjBuilder::append(std::string_view fieldName, Date_t value) {
    appendHeader(Date, fieldName);
    buf_.appendNum(value.toMillisSinceEpoch());
    return *this;
}

BSONObjBuilder& BSONObjBuilder::append(std::string_view fieldName, const OID& value) {
    appendHeader(jstOID, fieldName);
    buf_.appendBuf(value.view(), OID::kOIDSize);
    return *this;
}

BSONObjBuilder& BSONObjBuilder::append(std::string_view fieldName, Timestamp value) {
    appendHeader(bsonTimestamp, fieldName);
    buf_.appendNum(static_cast<long long>(value.asULL()));
    return *this;
}

BSONObjBuilder& BSONObjBuilder::append(std::string_view fieldName, const BSONObj& value) {
    appendHeader(Object, fieldName);
    buf_.appendBuf(value.objdata(), value.objsize());
    return *this;
}

BSONObjBuilder& BSONObjBuilder::append(std::string_view fieldName, const BSONArray& value) {
    return appendArray(fieldName, value);
}

BSONObjBuilder& BSONObjBuilder::append(std::string_view fieldName, NullLabeler) {
    return appendNull(fieldName);
}

BSONObjBuilder& BSONObjBuilder::append(std::string_view fieldName, UndefinedLabeler) {
    appendHeader(Undefined, fieldName);
    return *this;
}

BSONObjBuilder& BSONObjBuilder::append(std::string_view fieldName, MinKeyLabeler) {
    appendHeader(MinKey, fieldName);
    return *this;
}

BSONObjBuilder& BSONObjBuilder::append(std::string_view fieldName, MaxKeyLabeler) {
    appendHeader(MaxKey, fieldName);
    return *this;
}

BSONObjBuilder& BSONObjBuilder::append(const BSONElement& element) {
    invariant(!element.eoo());
    invariant(!doneCalled_);
    buf_.appendBuf(element.rawdata(), element.size());
    return *this;
}

BSONObjBuilder& BSONObjBuilder::appendAs(const BSONElement& element, std::string_view fieldName) {
    invariant(!element.eoo());
    appendHeader(element.type(), fieldName);
    buf_.appendBuf(element.value(), element.valuesize());
    return *this;
}

BSONObjBuilder& BSONObjBuilder::appendNull(std::string_view fieldName) {
    appendHeader(jstNULL, fieldName);
    return *this;
}

BSONObjBuilder& BSONObjBuilder::appendArray(std::string_view fieldName, const BSONObj& array) {
    appendHeader(Array, fieldName);
    buf_.appendBuf(array.objdata(), array.objsize());
    return *this;
}

BSONObjBuilder& BSONObjBuilder::appendBinData(std::string_view fieldName,
                                              int length,
                                              BinDataType subtype,
                                              const void* data) {
    appendHeader(BinData, fieldName);
    buf_.appendNum(length);
    buf_.appendNum(static_cast<char>(subtype));
    buf_.appendBuf(data, length);
    return *this;
}

BSONObjBuilder& BSONObjBuilder::appendRegex(std::string_view fieldName,
                                            std::string_view pattern,
                                            std::string_view options) {
    uassert(ErrorCodes::BadValue,
            "regular expressions cannot contain null bytes",
            pattern.find('\0') == std::string_view::npos &&
                options.find('\0') == std::string_view::npos);
    appendHeader(RegEx, fieldName);
    buf_.appendStr(pattern);
    buf_.appendStr(options);
    return *this;
}

BufBuilder& BSONObjBuilder::subobjStart(std::string_view fieldName) {
    appendHeader(Object, fieldName);
    return buf_;
}

BufBuilder& BSONObjBuilder::subarrayStart(std::string_view fieldName) {
    appendHeader(Array, fieldName);
    return buf_;
}

char* BSONObjBuilder::finish() {
    if (!doneCalled_) {
        buf_.claimReservedBytes(1);
        buf_.appendNum(static_cast<char>(EOO));
        DataView(buf_.buf() + offset_).write(buf_.len() - offset_);
        doneCalled_ = true;
    }
    return buf_.buf() + offset_;
}

BSONObj BSONObjBuilder::obj() {
    invariant(ownedBuffer_ && !doneCalled_);
    finish();
    return BSONObj(buf_.release());
}

BSONObj BSONObjBuilder::done() {
    return BSONObj(finish());
}

} // namespace mongo
