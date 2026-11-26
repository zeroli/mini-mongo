#pragma once

#include <string>

namespace mongo {

// Extra output of a match. When requested, records which array element made a document match,
// e.g. "1" for {grades: {$gt: 90}} against {grades: [80, 95]}. The positional update operator
// ($set: {"grades.$": ...}) uses it in Step 9.
class MatchDetails {
public:
    void requestElemMatchKey() {
        elemMatchKeyRequested_ = true;
    }

    bool needRecord() const {
        return elemMatchKeyRequested_;
    }

    bool hasElemMatchKey() const {
        return hasElemMatchKey_;
    }

    const std::string& elemMatchKey() const {
        return elemMatchKey_;
    }

    void setElemMatchKey(std::string key) {
        if (elemMatchKeyRequested_) {
            elemMatchKey_ = std::move(key);
            hasElemMatchKey_ = true;
        }
    }

    void resetOutput() {
        hasElemMatchKey_ = false;
        elemMatchKey_.clear();
    }

private:
    bool elemMatchKeyRequested_ = false;
    bool hasElemMatchKey_ = false;
    std::string elemMatchKey_;
};

} // namespace mongo
