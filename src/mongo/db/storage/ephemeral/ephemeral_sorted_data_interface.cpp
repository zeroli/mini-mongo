#include "mongo/db/storage/ephemeral/ephemeral_sorted_data_interface.h"

#include <iterator>

#include "mongo/db/storage/key_string.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

using Entries = std::map<std::string, BSONObj, std::less<>>;

bool startsWith(std::string_view text, std::string_view prefix) {
    return text.substr(0, prefix.size()) == prefix;
}

} // namespace

// Re-seeks from the last returned KeyString on every call, like the ephemeral record cursor.
class EphemeralSortedDataInterface::EphemeralCursor : public SortedDataInterface::Cursor {
public:
    EphemeralCursor(const Entries* entries, std::mutex* mutex, bool forward)
        : entries_(entries), mutex_(mutex), forward_(forward) {}

    std::optional<IndexKeyEntry> seek(std::string_view keyString) override {
        exhausted_ = false;
        std::lock_guard<std::mutex> guard(*mutex_);
        if (forward_) {
            return positionAt(entries_->lower_bound(keyString));
        }
        return positionAt(before(entries_->upper_bound(keyString)));
    }

    std::optional<IndexKeyEntry> next() override {
        if (exhausted_) {
            return std::nullopt;
        }
        std::lock_guard<std::mutex> guard(*mutex_);
        if (!lastKey_) {
            return positionAt(forward_ ? entries_->begin() : before(entries_->end()));
        }
        if (forward_) {
            return positionAt(entries_->upper_bound(*lastKey_));
        }
        return positionAt(before(entries_->lower_bound(*lastKey_)));
    }

    void save() override {}

    bool restore() override {
        return true;
    }

private:
    // The element before `it`, or end() if there is none.
    Entries::const_iterator before(Entries::const_iterator it) const {
        return it == entries_->begin() ? entries_->end() : std::prev(it);
    }

    std::optional<IndexKeyEntry> positionAt(Entries::const_iterator it) {
        if (it == entries_->end()) {
            exhausted_ = true;
            return std::nullopt;
        }
        lastKey_ = it->first;
        return IndexKeyEntry{it->second, key_string::decodeRecordIdAtEnd(it->first)};
    }

    const Entries* entries_;
    std::mutex* mutex_;
    bool forward_;
    std::optional<std::string> lastKey_;
    bool exhausted_ = false;
};

void EphemeralSortedDataInterface::insert(OperationContext* opCtx,
                                          const std::string& keyString,
                                          const BSONObj& key) {
    invariant(opCtx->recoveryUnit()->inUnitOfWork());
    std::lock_guard<std::mutex> guard(mutex_);
    if (!entries_.emplace(keyString, key.getOwned()).second) {
        return;
    }
    opCtx->recoveryUnit()->onRollback([this, keyString] {
        std::lock_guard<std::mutex> rollbackGuard(mutex_);
        entries_.erase(keyString);
    });
}

void EphemeralSortedDataInterface::unindex(OperationContext* opCtx, const std::string& keyString) {
    invariant(opCtx->recoveryUnit()->inUnitOfWork());
    std::lock_guard<std::mutex> guard(mutex_);
    const auto it = entries_.find(keyString);
    if (it == entries_.end()) {
        return;
    }
    BSONObj key = it->second;
    entries_.erase(it);
    opCtx->recoveryUnit()->onRollback([this, keyString, key] {
        std::lock_guard<std::mutex> rollbackGuard(mutex_);
        entries_.emplace(keyString, key);
    });
}

Status EphemeralSortedDataInterface::dupKeyCheck(OperationContext*, std::string_view keyString) const {
    std::lock_guard<std::mutex> guard(mutex_);
    const std::string_view prefix = key_string::withoutRecordId(keyString);
    const RecordId self = key_string::decodeRecordIdAtEnd(keyString);
    for (auto it = entries_.lower_bound(prefix); it != entries_.end() && startsWith(it->first, prefix); ++it) {
        if (key_string::decodeRecordIdAtEnd(it->first) != self) {
            return Status(ErrorCodes::DuplicateKey, "duplicate key");
        }
    }
    return Status::OK();
}

std::optional<RecordId> EphemeralSortedDataInterface::findLoc(OperationContext*,
                                                              std::string_view keyWithoutRecordId) const {
    std::lock_guard<std::mutex> guard(mutex_);
    const auto it = entries_.lower_bound(keyWithoutRecordId);
    if (it == entries_.end() || !startsWith(it->first, keyWithoutRecordId) ||
        it->first.size() != keyWithoutRecordId.size() + 8) {
        return std::nullopt;
    }
    return key_string::decodeRecordIdAtEnd(it->first);
}

long long EphemeralSortedDataInterface::numEntries(OperationContext*) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return static_cast<long long>(entries_.size());
}

std::unique_ptr<SortedDataInterface::Cursor> EphemeralSortedDataInterface::newCursor(OperationContext*,
                                                                                     bool forward) const {
    return std::make_unique<EphemeralCursor>(&entries_, &mutex_, forward);
}

} // namespace mongo
