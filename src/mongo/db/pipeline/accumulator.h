#pragma once

#include <memory>
#include <string_view>

#include "mongo/db/pipeline/value.h"

namespace mongo {

// Folds the values of one group into a result, e.g. {total: {$sum: "$price"}}. Supported:
// $sum $avg $min $max $first $last $push $addToSet (and $count, which $group rewrites to $sum: 1).
class Accumulator {
public:
    virtual ~Accumulator() = default;

    virtual void process(const Value& value) = 0;

    virtual Value getValue() const = 0;

    // nullptr for an unknown name such as "$median".
    static std::unique_ptr<Accumulator> make(std::string_view name);
};

} // namespace mongo
