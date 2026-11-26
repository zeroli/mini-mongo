#pragma once

#include <string>
#include <vector>

#include "mongo/bson/bsonobj.h"
#include "mongo/bson/ordering.h"

namespace mongo {

// The immutable definition of one index, parsed from its (validated) spec
// {v: 2, key: {a: 1}, name: "a_1", unique: true}.
class IndexDescriptor {
public:
    static constexpr const char* kIdIndexName = "_id_";

    explicit IndexDescriptor(BSONObj infoObj);

    // The spec as listIndexes / getIndexes() report it.
    const BSONObj& infoObj() const {
        return infoObj_;
    }

    const std::string& indexName() const {
        return name_;
    }

    const BSONObj& keyPattern() const {
        return keyPattern_;
    }

    const std::vector<std::string>& fieldNames() const {
        return fieldNames_;
    }

    int getNumFields() const {
        return static_cast<int>(fieldNames_.size());
    }

    Ordering ordering() const {
        return ordering_;
    }

    bool unique() const {
        return unique_;
    }

    bool isSparse() const {
        return sparse_;
    }

    bool isIdIndex() const {
        return isIdIndexPattern(keyPattern_);
    }

    // {_id: 1} or {_id: -1}.
    static bool isIdIndexPattern(const BSONObj& keyPattern);

    // The spec of the _id index every collection gets on creation.
    static BSONObj idIndexSpec();

    // The default index name, as drivers and the shell generate it: {a: 1, "b.c": -1} -> "a_1_b.c_-1".
    static std::string makeIndexName(const BSONObj& keyPattern);

    enum class Comparison {
        kDifferent,   // Different key pattern: a different index.
        kEquivalent,  // Same key pattern but other options (unique, sparse) differ.
        kIdentical,
    };
    Comparison compareIndexOptions(const IndexDescriptor& other) const;

private:
    BSONObj infoObj_;
    std::string name_;
    BSONObj keyPattern_;
    std::vector<std::string> fieldNames_;
    Ordering ordering_;
    bool unique_;
    bool sparse_;
};

} // namespace mongo
