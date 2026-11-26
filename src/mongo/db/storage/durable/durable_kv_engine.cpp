#include "mongo/db/storage/durable/durable_kv_engine.h"

#include <algorithm>
#include <filesystem>

#include "mongo/bson/bson_validate.h"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/storage/durable/file_io.h"
#include "mongo/util/assert_util.h"
#include "mongo/util/crc32c.h"

namespace mongo {

namespace {

// Collects the redo operations of one unit of work and appends them to the journal as a single
// entry when it commits; an aborted unit of work leaves no trace in the journal.
class DurableRecoveryUnit : public RecoveryUnit {
public:
    explicit DurableRecoveryUnit(Journal* journal) : journal_(journal) {}

    ~DurableRecoveryUnit() override {
        // The base destructor would abort without calling doAbortUnitOfWork().
        if (inUnitOfWork()) {
            abortUnitOfWork();
        }
    }

    void logOp(BSONObj op) {
        invariant(inUnitOfWork());
        ops_.push_back(std::move(op));
    }

protected:
    void doCommitUnitOfWork() override {
        if (!ops_.empty()) {
            journal_->append(ops_);
            ops_.clear();
        }
    }

    void doAbortUnitOfWork() override {
        ops_.clear();
    }

private:
    Journal* journal_;
    std::vector<BSONObj> ops_;
};

void logOp(OperationContext* opCtx, BSONObj op) {
    auto* recoveryUnit = dynamic_cast<DurableRecoveryUnit*>(opCtx->recoveryUnit());
    invariant(recoveryUnit);
    recoveryUnit->logOp(std::move(op));
}

BSONObj putOp(const std::string& ident, const RecordId& id, const char* data, int size) {
    BSONObjBuilder builder;
    builder.append("op", "put");
    builder.append("ident", ident);
    builder.append("id", id.getLong());
    builder.appendBinData("data", size, BinDataGeneral, data);
    return builder.obj();
}

BSONObj indexInsertOp(const std::string& ident, const std::string& keyString, const BSONObj& key) {
    BSONObjBuilder builder;
    builder.append("op", "index");
    builder.append("ident", ident);
    builder.appendBinData("ks", static_cast<int>(keyString.size()), BinDataGeneral, keyString.data());
    builder.append("key", key);
    return builder.obj();
}

BSONObj indexRemoveOp(const std::string& ident, const std::string& keyString) {
    BSONObjBuilder builder;
    builder.append("op", "unindex");
    builder.append("ident", ident);
    builder.appendBinData("ks", static_cast<int>(keyString.size()), BinDataGeneral, keyString.data());
    return builder.obj();
}

std::string binDataString(const BSONElement& element) {
    int length = 0;
    const char* data = element.binData(length);
    return std::string(data, static_cast<std::size_t>(length));
}

void appendDocument(std::string& out, const BSONObj& doc) {
    out.append(doc.objdata(), static_cast<std::size_t>(doc.objsize()));
}

// Reads the BSON documents of a checkpoint file one by one.
class DocumentReader {
public:
    explicit DocumentReader(const std::string& bytes) : bytes_(bytes) {}

    std::size_t offset() const {
        return offset_;
    }

    BSONObj next() {
        if (offset_ >= bytes_.size() || !validateBSON(bytes_.data() + offset_, bytes_.size() - offset_).isOK()) {
            FileIO::fatal("checkpoint is corrupt at byte " + std::to_string(offset_));
        }
        BSONObj doc(bytes_.data() + offset_);
        offset_ += static_cast<std::size_t>(doc.objsize());
        return doc;
    }

private:
    const std::string& bytes_;
    std::size_t offset_ = 0;
};

class DurableRecordStore : public EphemeralRecordStore {
public:
    using EphemeralRecordStore::EphemeralRecordStore;

    const char* name() const override {
        return "durable";
    }

    StatusWith<RecordId> insertRecord(OperationContext* opCtx, const char* data, int size) override {
        auto id = EphemeralRecordStore::insertRecord(opCtx, data, size);
        if (id.isOK()) {
            logOp(opCtx, putOp(ident(), id.getValue(), data, size));
        }
        return id;
    }

    Status updateRecord(OperationContext* opCtx, const RecordId& id, const char* data, int size) override {
        Status status = EphemeralRecordStore::updateRecord(opCtx, id, data, size);
        if (status.isOK()) {
            logOp(opCtx, putOp(ident(), id, data, size));
        }
        return status;
    }

    void deleteRecord(OperationContext* opCtx, const RecordId& id) override {
        EphemeralRecordStore::deleteRecord(opCtx, id);
        logOp(opCtx, BSON("op" << "delete" << "ident" << ident() << "id" << id.getLong()));
    }

    Status truncate(OperationContext* opCtx) override {
        Status status = EphemeralRecordStore::truncate(opCtx);
        if (status.isOK()) {
            logOp(opCtx, BSON("op" << "truncate" << "ident" << ident()));
        }
        return status;
    }

    // Recovery: applies a logged operation directly, outside any unit of work. Replaying an
    // operation twice gives the same result.
    void replayPut(const RecordId& id, const std::string& data) {
        std::lock_guard<std::mutex> guard(mutex_);
        putRecord(id, copyRecord(data.data(), static_cast<int>(data.size())));
        nextId_ = std::max(nextId_, id.getLong() + 1);
    }

    void replayDelete(const RecordId& id) {
        std::lock_guard<std::mutex> guard(mutex_);
        if (records_.count(id) > 0) {
            eraseRecord(id);
        }
    }

    void replayTruncate() {
        std::lock_guard<std::mutex> guard(mutex_);
        records_.clear();
        dataSize_ = 0;
    }

    void setNextId(long long nextId) {
        std::lock_guard<std::mutex> guard(mutex_);
        nextId_ = nextId;
    }

    // {table, kind: "recordStore", nextId, numRecords}, then {id, data} per record.
    void writeCheckpoint(std::string& out) const {
        std::lock_guard<std::mutex> guard(mutex_);
        appendDocument(out, BSON("table" << ident() << "kind" << "recordStore" << "nextId" << nextId_ << "numRecords"
                                         << static_cast<long long>(records_.size())));
        for (const auto& [id, record] : records_) {
            BSONObjBuilder builder;
            builder.append("id", id.getLong());
            builder.appendBinData("data", record.size, BinDataGeneral, record.buffer.get());
            appendDocument(out, builder.obj());
        }
    }
};

class DurableSortedDataInterface : public EphemeralSortedDataInterface {
public:
    using EphemeralSortedDataInterface::EphemeralSortedDataInterface;

    void insert(OperationContext* opCtx, const std::string& keyString, const BSONObj& key) override {
        EphemeralSortedDataInterface::insert(opCtx, keyString, key);
        logOp(opCtx, indexInsertOp(ident(), keyString, key));
    }

    void unindex(OperationContext* opCtx, const std::string& keyString) override {
        EphemeralSortedDataInterface::unindex(opCtx, keyString);
        logOp(opCtx, indexRemoveOp(ident(), keyString));
    }

    void replayInsert(const std::string& keyString, const BSONObj& key) {
        std::lock_guard<std::mutex> guard(mutex_);
        entries_[keyString] = key.getOwned();
    }

    void replayRemove(const std::string& keyString) {
        std::lock_guard<std::mutex> guard(mutex_);
        entries_.erase(keyString);
    }

    // {table, kind: "index", ordering, unique, numEntries}, then {ks, key} per entry.
    void writeCheckpoint(std::string& out) const {
        std::lock_guard<std::mutex> guard(mutex_);
        appendDocument(out, BSON("table" << ident() << "kind" << "index" << "ordering"
                                         << static_cast<long long>(getOrdering().bits()) << "unique" << isUnique()
                                         << "numEntries" << static_cast<long long>(entries_.size())));
        for (const auto& [keyString, key] : entries_) {
            BSONObjBuilder builder;
            builder.appendBinData("ks", static_cast<int>(keyString.size()), BinDataGeneral, keyString.data());
            builder.append("key", key);
            appendDocument(out, builder.obj());
        }
    }
};

} // namespace

std::string DurableKVEngine::checkpointPath(const std::string& dbpath) {
    return (std::filesystem::path(dbpath) / "checkpoint.bson").string();
}

std::string DurableKVEngine::journalPath(const std::string& dbpath) {
    return (std::filesystem::path(dbpath) / "journal").string();
}

DurableKVEngine::DurableKVEngine(std::string dbpath) : dbpath_(std::move(dbpath)) {
    uassert(ErrorCodes::NonExistentPath,
            "Data directory " + dbpath_ + " not found. Create the missing directory or specify another path using --dbpath.",
            std::filesystem::is_directory(dbpath_));

    long long lastLsn = 0;
    if (const auto bytes = FileIO::readFile(checkpointPath(dbpath_))) {
        lastLsn = loadCheckpoint(*bytes);
        recoveryStats_.fromCheckpoint = true;
        recoveryStats_.checkpointLsn = lastLsn;
    }

    const Journal::Contents journal = Journal::read(journalPath(dbpath_));
    for (const JournalEntry& entry : journal.entries) {
        if (entry.lsn <= recoveryStats_.checkpointLsn) {
            ++recoveryStats_.entriesSkipped;
            continue;
        }
        for (const BSONObj& op : entry.ops) {
            applyOp(op);
        }
        ++recoveryStats_.entriesApplied;
        lastLsn = entry.lsn;
    }
    recoveryStats_.tornBytes = journal.totalBytes - journal.validBytes;

    journal_ = std::make_unique<Journal>(journalPath(dbpath_));
    journal_->setLastLsn(lastLsn);
    // Also discards a torn journal tail, which must not end up in front of new entries.
    checkpoint();
}

std::unique_ptr<RecoveryUnit> DurableKVEngine::newRecoveryUnit() {
    return std::make_unique<DurableRecoveryUnit>(journal_.get());
}

std::unique_ptr<EphemeralRecordStore> DurableKVEngine::makeRecordStore(const std::string& ident) {
    return std::make_unique<DurableRecordStore>(ident);
}

std::unique_ptr<EphemeralSortedDataInterface> DurableKVEngine::makeSortedDataInterface(const std::string& ident,
                                                                                       Ordering ordering,
                                                                                       bool unique) {
    return std::make_unique<DurableSortedDataInterface>(ident, ordering, unique);
}

Status DurableKVEngine::createRecordStore(OperationContext* opCtx, std::string_view ident) {
    Status status = EphemeralKVEngine::createRecordStore(opCtx, ident);
    if (status.isOK()) {
        logOp(opCtx, BSON("op" << "createRecordStore" << "ident" << ident));
    }
    return status;
}

Status DurableKVEngine::createSortedDataInterface(OperationContext* opCtx,
                                                  std::string_view ident,
                                                  Ordering ordering,
                                                  bool unique) {
    Status status = EphemeralKVEngine::createSortedDataInterface(opCtx, ident, ordering, unique);
    if (status.isOK()) {
        logOp(opCtx, BSON("op" << "createIndex" << "ident" << ident << "ordering"
                               << static_cast<long long>(ordering.bits()) << "unique" << unique));
    }
    return status;
}

Status DurableKVEngine::dropIdent(OperationContext* opCtx, std::string_view ident) {
    Status status = EphemeralKVEngine::dropIdent(opCtx, ident);
    if (status.isOK()) {
        logOp(opCtx, BSON("op" << "drop" << "ident" << ident));
    }
    return status;
}

void DurableKVEngine::flushJournal() {
    journal_->sync();
}

void DurableKVEngine::checkpoint() {
    std::lock_guard<std::mutex> guard(mutex_);
    std::string out;
    appendDocument(out, BSON("format" << "mini-mongo checkpoint" << "version" << 1 << "lsn" << journal_->lastLsn()
                                      << "numTables"
                                      << static_cast<long long>(recordStores_.size() + sortedDataInterfaces_.size())));
    for (const auto& [ident, recordStore] : recordStores_) {
        static_cast<const DurableRecordStore*>(recordStore.get())->writeCheckpoint(out);
    }
    for (const auto& [ident, index] : sortedDataInterfaces_) {
        static_cast<const DurableSortedDataInterface*>(index.get())->writeCheckpoint(out);
    }
    // The checksum covers everything before the trailer.
    appendDocument(out, BSON("end" << true << "crc" << static_cast<long long>(crc32c(out.data(), out.size()))));
    FileIO::writeFileAtomically(checkpointPath(dbpath_), out);
    // A crash right here leaves entries in the journal that the new checkpoint already contains;
    // recovery skips them by their LSN.
    journal_->truncate();
}

long long DurableKVEngine::loadCheckpoint(const std::string& bytes) {
    DocumentReader reader(bytes);
    const BSONObj header = reader.next();
    if (header["format"].str() != "mini-mongo checkpoint" || header["version"].numberInt() != 1) {
        FileIO::fatal("unknown checkpoint format: " + header.toString());
    }
    const long long numTables = header["numTables"].numberLong();
    for (long long table = 0; table < numTables; ++table) {
        const BSONObj description = reader.next();
        const std::string ident = description["table"].str();
        if (description["kind"].str() == "recordStore") {
            auto recordStore = std::make_unique<DurableRecordStore>(ident);
            const long long numRecords = description["numRecords"].numberLong();
            for (long long i = 0; i < numRecords; ++i) {
                const BSONObj record = reader.next();
                recordStore->replayPut(RecordId(record["id"].numberLong()), binDataString(record["data"]));
            }
            recordStore->setNextId(description["nextId"].numberLong());
            recordStores_.emplace(ident, std::move(recordStore));
        } else {
            auto index = std::make_unique<DurableSortedDataInterface>(
                ident, Ordering::fromBits(static_cast<std::uint32_t>(description["ordering"].numberLong())),
                description["unique"].trueValue());
            const long long numEntries = description["numEntries"].numberLong();
            for (long long i = 0; i < numEntries; ++i) {
                const BSONObj entry = reader.next();
                index->replayInsert(binDataString(entry["ks"]), entry["key"].embeddedObject());
            }
            sortedDataInterfaces_.emplace(ident, std::move(index));
        }
    }
    const std::size_t trailerOffset = reader.offset();
    const BSONObj trailer = reader.next();
    if (!trailer["end"].trueValue() ||
        static_cast<std::uint32_t>(trailer["crc"].numberLong()) != crc32c(bytes.data(), trailerOffset)) {
        FileIO::fatal("checkpoint checksum mismatch");
    }
    return header["lsn"].numberLong();
}

void DurableKVEngine::applyOp(const BSONObj& op) {
    const std::string type = op["op"].str();
    const std::string ident = op["ident"].str();
    const auto recordStore = [&] {
        const auto it = recordStores_.find(ident);
        if (it == recordStores_.end()) {
            FileIO::fatal("journal refers to unknown table " + ident);
        }
        return static_cast<DurableRecordStore*>(it->second.get());
    };
    const auto index = [&] {
        const auto it = sortedDataInterfaces_.find(ident);
        if (it == sortedDataInterfaces_.end()) {
            FileIO::fatal("journal refers to unknown index " + ident);
        }
        return static_cast<DurableSortedDataInterface*>(it->second.get());
    };

    if (type == "put") {
        recordStore()->replayPut(RecordId(op["id"].numberLong()), binDataString(op["data"]));
    } else if (type == "delete") {
        recordStore()->replayDelete(RecordId(op["id"].numberLong()));
    } else if (type == "truncate") {
        recordStore()->replayTruncate();
    } else if (type == "index") {
        index()->replayInsert(binDataString(op["ks"]), op["key"].embeddedObject());
    } else if (type == "unindex") {
        index()->replayRemove(binDataString(op["ks"]));
    } else if (type == "createRecordStore") {
        if (!hasIdent(ident)) {
            recordStores_.emplace(ident, makeRecordStore(ident));
        }
    } else if (type == "createIndex") {
        if (!hasIdent(ident)) {
            sortedDataInterfaces_.emplace(
                ident, makeSortedDataInterface(ident, Ordering::fromBits(static_cast<std::uint32_t>(op["ordering"].numberLong())),
                                               op["unique"].trueValue()));
        }
    } else if (type == "drop") {
        recordStores_.erase(ident);
        sortedDataInterfaces_.erase(ident);
    } else {
        FileIO::fatal("unknown journal operation: " + op.toString());
    }
}

} // namespace mongo
