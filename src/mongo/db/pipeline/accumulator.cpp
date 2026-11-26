#include "mongo/db/pipeline/accumulator.h"

#include <set>
#include <vector>

namespace mongo {

namespace {

// Non-numeric values are ignored, so {$sum: "$name"} is 0.
class AccumulatorSum : public Accumulator {
public:
    void process(const Value& value) override {
        if (value.isNumeric()) {
            sum_.apply(value.element());
        }
    }
    Value getValue() const override {
        return sum_.result();
    }

private:
    NumericFold sum_{false};
};

class AccumulatorAvg : public Accumulator {
public:
    void process(const Value& value) override {
        if (value.isNumeric()) {
            total_ += value.element().numberDouble();
            ++count_;
        }
    }
    Value getValue() const override {
        return count_ == 0 ? Value::null() : Value::fromDouble(total_ / count_);
    }

private:
    double total_ = 0;
    long long count_ = 0;
};

// $min and $max skip null and missing values.
template <bool IsMax>
class AccumulatorMinMax : public Accumulator {
public:
    void process(const Value& value) override {
        if (value.nullish()) {
            return;
        }
        const int order = Value::compare(value, best_);
        if (best_.missing() || (IsMax ? order > 0 : order < 0)) {
            best_ = value;
        }
    }
    Value getValue() const override {
        return best_.missing() ? Value::null() : best_;
    }

private:
    Value best_;
};

class AccumulatorFirst : public Accumulator {
public:
    void process(const Value& value) override {
        if (!seen_) {
            first_ = value;
            seen_ = true;
        }
    }
    Value getValue() const override {
        return first_.missing() ? Value::null() : first_;
    }

private:
    bool seen_ = false;
    Value first_;
};

class AccumulatorLast : public Accumulator {
public:
    void process(const Value& value) override {
        last_ = value;
    }
    Value getValue() const override {
        return last_.missing() ? Value::null() : last_;
    }

private:
    Value last_;
};

class AccumulatorPush : public Accumulator {
public:
    void process(const Value& value) override {
        if (!value.missing()) {
            values_.push_back(value);
        }
    }
    Value getValue() const override {
        return Value::fromArray(values_);
    }

private:
    std::vector<Value> values_;
};

// Keeps first-seen order; MongoDB leaves the order unspecified.
class AccumulatorAddToSet : public Accumulator {
public:
    void process(const Value& value) override {
        if (!value.missing() && seen_.insert(value).second) {
            values_.push_back(value);
        }
    }
    Value getValue() const override {
        return Value::fromArray(values_);
    }

private:
    std::set<Value, ValueLess> seen_;
    std::vector<Value> values_;
};

} // namespace

std::unique_ptr<Accumulator> Accumulator::make(std::string_view name) {
    if (name == "$sum") {
        return std::make_unique<AccumulatorSum>();
    }
    if (name == "$avg") {
        return std::make_unique<AccumulatorAvg>();
    }
    if (name == "$min") {
        return std::make_unique<AccumulatorMinMax<false>>();
    }
    if (name == "$max") {
        return std::make_unique<AccumulatorMinMax<true>>();
    }
    if (name == "$first") {
        return std::make_unique<AccumulatorFirst>();
    }
    if (name == "$last") {
        return std::make_unique<AccumulatorLast>();
    }
    if (name == "$push") {
        return std::make_unique<AccumulatorPush>();
    }
    if (name == "$addToSet") {
        return std::make_unique<AccumulatorAddToSet>();
    }
    return nullptr;
}

} // namespace mongo
