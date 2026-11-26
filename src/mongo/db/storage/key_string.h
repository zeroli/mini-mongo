#pragma once

#include <string>
#include <string_view>

#include "mongo/bson/bsonobj.h"
#include "mongo/bson/ordering.h"
#include "mongo/db/record_id.h"

namespace mongo {
namespace key_string {

// Where a query bound sits relative to the index entries equal to it. Stored entries are always
// kInclusive; seeking with kExclusiveBefore/kExclusiveAfter positions before/after every entry
// whose key equals the bound.
enum class Discriminator {
    kInclusive,
    kExclusiveBefore,
    kExclusiveAfter,
};

// Encodes index keys as byte strings whose memcmp order equals the BSON order of the keys
// (BSONObj::woCompare with the index Ordering). The storage engine then only needs an ordered
// map of byte strings; it never has to understand BSON.
//
// Layout: <value>...<value> [kLess | kGreater] kEnd [RecordId: 8 bytes big-endian].
// Each value starts with a type byte that respects the canonical cross-type order; descending
// fields are stored with every byte inverted.
//
// MongoDB additionally records "TypeBits" so that the original BSON types (int vs double,
// string vs symbol) can be decoded back; mini-mongo keeps the BSON key next to the entry instead.
class Builder {
public:
    explicit Builder(Ordering ordering) : ordering_(ordering) {}

    // Encodes every element of `key` (field names are ignored) and the discriminator.
    Builder(Ordering ordering, const BSONObj& key, Discriminator discriminator = Discriminator::kInclusive);

    // Appends the next key component. EOO is encoded as null, like a missing field.
    void appendBSONElement(const BSONElement& element);

    // Ends the values; only one discriminator may be appended.
    void appendDiscriminator(Discriminator discriminator);

    // Ends the values (if not yet ended) and appends the RecordId.
    void appendRecordId(const RecordId& recordId);

    // The encoded bytes, ending the values if needed.
    const std::string& getBuffer();

private:
    void endValues(Discriminator discriminator);

    Ordering ordering_;
    int numValues_ = 0;
    bool ended_ = false;
    std::string buffer_;
};

// Shorthand for Builder(ordering, key, discriminator).getBuffer().
std::string encode(const BSONObj& key, Ordering ordering, Discriminator discriminator = Discriminator::kInclusive);

// For an entry produced by appendRecordId: the trailing RecordId and the part before it.
RecordId decodeRecordIdAtEnd(std::string_view keyString);
std::string_view withoutRecordId(std::string_view keyString);

// Appends a RecordId to a finished key, giving the form stored in the index.
std::string withRecordId(std::string_view keyString, const RecordId& recordId);

// Upper-case hex for debugging and tests.
std::string toHex(std::string_view keyString);

} // namespace key_string
} // namespace mongo
