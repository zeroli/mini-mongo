#pragma once

#include <memory>
#include <string>
#include <string_view>

#include "mongo/bson/bsonmisc.h"
#include "mongo/bson/bsonobj.h"
#include "mongo/bson/bsontypes.h"
#include "mongo/bson/util/builder.h"
#include "mongo/util/time_support.h"

namespace mongo {

class BSONObjBuilderValueStream;

// Builds a BSON document by appending elements in order.
//
// A top-level builder owns its buffer:
//     BSONObjBuilder builder;
//     builder.append("name", "Alice").append("age", 30);
//     BSONObj doc = builder.obj();
//
// A sub-builder writes a nested document directly into its parent's buffer, avoiding a copy:
//     BSONObjBuilder address(builder.subobjStart("address"));
//     address.append("city", "Paris");
//     address.done();  // Or let the destructor finish it.
// Do not touch the parent until the sub-builder is done.
class BSONObjBuilder {
public:
    BSONObjBuilder();
    explicit BSONObjBuilder(BufBuilder& parentBuffer);

    BSONObjBuilder(const BSONObjBuilder&) = delete;
    BSONObjBuilder& operator=(const BSONObjBuilder&) = delete;

    // Finishes an unfinished sub-builder so the parent's bytes stay well-formed.
    ~BSONObjBuilder();

    BSONObjBuilder& append(std::string_view fieldName, double value);
    BSONObjBuilder& append(std::string_view fieldName, int value);
    BSONObjBuilder& append(std::string_view fieldName, long long value);
    BSONObjBuilder& append(std::string_view fieldName, bool value);
    // Without this overload a string literal would convert to bool rather than string_view.
    BSONObjBuilder& append(std::string_view fieldName, const char* value);
    BSONObjBuilder& append(std::string_view fieldName, std::string_view value);
    BSONObjBuilder& append(std::string_view fieldName, Date_t value);
    BSONObjBuilder& append(std::string_view fieldName, const OID& value);
    BSONObjBuilder& append(std::string_view fieldName, Timestamp value);
    BSONObjBuilder& append(std::string_view fieldName, const BSONObj& value);
    BSONObjBuilder& append(std::string_view fieldName, const BSONArray& value);
    BSONObjBuilder& append(std::string_view fieldName, NullLabeler);
    BSONObjBuilder& append(std::string_view fieldName, UndefinedLabeler);
    BSONObjBuilder& append(std::string_view fieldName, MinKeyLabeler);
    BSONObjBuilder& append(std::string_view fieldName, MaxKeyLabeler);

    // Copies an element verbatim, keeping its field name.
    BSONObjBuilder& append(const BSONElement& element);
    // Copies an element's value under a new field name.
    BSONObjBuilder& appendAs(const BSONElement& element, std::string_view fieldName);
    // Same as appendAs; lets elements flow through `<<` and BSONArrayBuilder.
    BSONObjBuilder& append(std::string_view fieldName, const BSONElement& element) {
        return appendAs(element, fieldName);
    }

    BSONObjBuilder& appendNull(std::string_view fieldName);
    // Appends `_id` with a freshly generated ObjectId.
    BSONObjBuilder& genOID() {
        return append("_id", OID::gen());
    }
    BSONObjBuilder& appendArray(std::string_view fieldName, const BSONObj& array);
    BSONObjBuilder& appendBinData(std::string_view fieldName,
                                  int length,
                                  BinDataType subtype,
                                  const void* data);
    BSONObjBuilder& appendRegex(std::string_view fieldName,
                                std::string_view pattern,
                                std::string_view options = "");

    // Writes the header of an Object/Array element and returns the buffer for a sub-builder.
    BufBuilder& subobjStart(std::string_view fieldName);
    BufBuilder& subarrayStart(std::string_view fieldName);

    // Starts `builder << "field" << value` streaming syntax.
    BSONObjBuilderValueStream operator<<(std::string_view fieldName);

    // Finishes the document and transfers ownership of the buffer. Only for top-level builders;
    // the builder must not be used afterwards.
    BSONObj obj();

    // Finishes the document and returns an unowned view into the buffer.
    BSONObj done();

    // Bytes written so far for this document.
    int len() const {
        return buf_.len() - offset_;
    }

    BufBuilder& bb() {
        return buf_;
    }

private:
    void appendHeader(BSONType type, std::string_view fieldName);

    // Appends EOO and patches the size prefix. Cannot fail because the EOO byte was reserved.
    char* finish();

    std::unique_ptr<BufBuilder> ownedBuffer_;
    BufBuilder& buf_;
    int offset_;
    bool doneCalled_ = false;
};

// The intermediate state after `builder << "field"`: the next `<<` supplies the value.
class BSONObjBuilderValueStream {
public:
    BSONObjBuilderValueStream(BSONObjBuilder& builder, std::string_view fieldName)
        : builder_(builder), fieldName_(fieldName) {}

    template <typename T>
    BSONObjBuilder& operator<<(const T& value) {
        builder_.append(fieldName_, value);
        return builder_;
    }

private:
    BSONObjBuilder& builder_;
    std::string_view fieldName_;
};

inline BSONObjBuilderValueStream BSONObjBuilder::operator<<(std::string_view fieldName) {
    return BSONObjBuilderValueStream(*this, fieldName);
}

// Builds an array: an object whose field names are the indexes "0", "1", "2", ...
class BSONArrayBuilder {
public:
    BSONArrayBuilder() = default;
    explicit BSONArrayBuilder(BufBuilder& parentBuffer) : builder_(parentBuffer) {}

    template <typename T>
    BSONArrayBuilder& append(const T& value) {
        builder_.append(std::to_string(numElements_++), value);
        return *this;
    }

    template <typename T>
    BSONArrayBuilder& operator<<(const T& value) {
        return append(value);
    }

    BufBuilder& subobjStart() {
        return builder_.subobjStart(std::to_string(numElements_++));
    }

    BufBuilder& subarrayStart() {
        return builder_.subarrayStart(std::to_string(numElements_++));
    }

    BSONArray arr() {
        return BSONArray(builder_.obj());
    }

    BSONObj done() {
        return builder_.done();
    }

    int arrSize() const {
        return numElements_;
    }

private:
    BSONObjBuilder builder_;
    int numElements_ = 0;
};

} // namespace mongo

// BSON("name" << "Alice" << "age" << 30) builds {name: "Alice", age: 30}.
#define BSON(x) ((::mongo::BSONObjBuilder() << x).obj())

// BSON_ARRAY("a" << 1 << 2.5) builds ["a", 1, 2.5].
#define BSON_ARRAY(x) ((::mongo::BSONArrayBuilder() << x).arr())
