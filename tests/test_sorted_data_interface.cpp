#include <string>
#include <vector>

#include "check.hpp"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/bson/json.h"
#include "mongo/db/storage/ephemeral/ephemeral_kv_engine.h"
#include "mongo/db/storage/key_string.h"
#include "mongo/db/storage/write_unit_of_work.h"

using namespace mongo;

namespace {

struct Fixture {
    EphemeralKVEngine engine;
    OperationContext opCtx{engine.newRecoveryUnit()};
    SortedDataInterface* index = nullptr;

    explicit Fixture(const char* keyPattern = "{a: 1}") {
        WriteUnitOfWork wuow(&opCtx);
        CHECK(engine.createSortedDataInterface(&opCtx, "index-1", Ordering::make(fromjson(keyPattern)), false).isOK());
        wuow.commit();
        index = engine.getSortedDataInterface("index-1");
    }

    Ordering ordering() const {
        return index->getOrdering();
    }

    std::string entry(const char* key, long long recordId) {
        return key_string::withRecordId(key_string::encode(fromjson(key), ordering()), RecordId(recordId));
    }

    void insert(const char* key, long long recordId) {
        WriteUnitOfWork wuow(&opCtx);
        index->insert(&opCtx, entry(key, recordId), fromjson(key));
        wuow.commit();
    }

    // "key@recordId" for every entry the cursor returns from its current position.
    std::string drain(SortedDataInterface::Cursor& cursor, std::optional<IndexKeyEntry> first) {
        std::string out;
        for (auto current = first; current; current = cursor.next()) {
            out += (out.empty() ? "" : " ") + current->key.firstElement().toString(false) + "@" +
                std::to_string(current->loc.getLong());
        }
        return out;
    }
};

void testInsertAndScan() {
    Fixture f;
    f.insert("{'': 'b'}", 2);
    f.insert("{'': 1}", 5);
    f.insert("{'': 'a'}", 3);
    f.insert("{'': 1.0}", 4);  // Same key as 1: ordered by RecordId.
    f.insert("{'': null}", 1);
    f.insert("{'': 1}", 5);  // Already there: no-op.
    CHECK_EQ(f.index->numEntries(&f.opCtx), 5LL);

    auto forward = f.index->newCursor(&f.opCtx, true);
    CHECK_EQ(f.drain(*forward, forward->next()), std::string("null@1 1.0@4 1@5 \"a\"@3 \"b\"@2"));
    auto backward = f.index->newCursor(&f.opCtx, false);
    CHECK_EQ(f.drain(*backward, backward->next()), std::string("\"b\"@2 \"a\"@3 1@5 1.0@4 null@1"));
}

void testSeek() {
    Fixture f;
    for (int i = 1; i <= 5; ++i) {
        f.insert(("{'': " + std::to_string(i * 10) + "}").c_str(), i);
    }
    const Ordering ordering = f.ordering();
    const auto bound = [&](int value, key_string::Discriminator discriminator) {
        return key_string::encode(BSON("" << value), ordering, discriminator);
    };
    using key_string::Discriminator;

    auto cursor = f.index->newCursor(&f.opCtx, true);
    CHECK_EQ(f.drain(*cursor, cursor->seek(bound(30, Discriminator::kExclusiveBefore))), std::string("30@3 40@4 50@5"));
    CHECK_EQ(f.drain(*cursor, cursor->seek(bound(30, Discriminator::kExclusiveAfter))), std::string("40@4 50@5"));
    CHECK_EQ(f.drain(*cursor, cursor->seek(bound(35, Discriminator::kInclusive))), std::string("40@4 50@5"));
    CHECK(!cursor->seek(bound(60, Discriminator::kInclusive)));

    auto backward = f.index->newCursor(&f.opCtx, false);
    CHECK_EQ(f.drain(*backward, backward->seek(bound(30, Discriminator::kExclusiveAfter))),
             std::string("30@3 20@2 10@1"));
    CHECK_EQ(f.drain(*backward, backward->seek(bound(30, Discriminator::kExclusiveBefore))), std::string("20@2 10@1"));
}

void testCursorSurvivesWrites() {
    Fixture f;
    f.insert("{'': 1}", 1);
    f.insert("{'': 2}", 2);
    f.insert("{'': 4}", 4);
    auto cursor = f.index->newCursor(&f.opCtx, true);
    CHECK(cursor->next()->loc == RecordId(1));
    cursor->save();
    {
        // Remove the entry the cursor is on and add one ahead of it.
        WriteUnitOfWork wuow(&f.opCtx);
        f.index->unindex(&f.opCtx, f.entry("{'': 1}", 1));
        f.index->insert(&f.opCtx, f.entry("{'': 3}", 3), fromjson("{'': 3}"));
        wuow.commit();
    }
    CHECK(cursor->restore());
    CHECK_EQ(f.drain(*cursor, cursor->next()), std::string("2@2 3@3 4@4"));
}

void testDupKeyCheckAndFindLoc() {
    Fixture f;
    f.insert("{'': 'x'}", 7);
    CHECK(f.index->dupKeyCheck(&f.opCtx, f.entry("{'': 'x'}", 7)).isOK());
    CHECK_EQ(f.index->dupKeyCheck(&f.opCtx, f.entry("{'': 'x'}", 8)).code(), ErrorCodes::DuplicateKey);
    CHECK(f.index->dupKeyCheck(&f.opCtx, f.entry("{'': 'xy'}", 8)).isOK());

    const std::string key = key_string::encode(fromjson("{'': 'x'}"), f.ordering());
    CHECK(f.index->findLoc(&f.opCtx, key) == RecordId(7));
    CHECK(!f.index->findLoc(&f.opCtx, key_string::encode(fromjson("{'': 'w'}"), f.ordering())));
}

void testRollback() {
    Fixture f;
    f.insert("{'': 1}", 1);
    {
        WriteUnitOfWork wuow(&f.opCtx);
        f.index->insert(&f.opCtx, f.entry("{'': 2}", 2), fromjson("{'': 2}"));
        f.index->unindex(&f.opCtx, f.entry("{'': 1}", 1));
        // No commit.
    }
    auto cursor = f.index->newCursor(&f.opCtx, true);
    CHECK_EQ(f.drain(*cursor, cursor->next()), std::string("1@1"));
}

void testEngineIdents() {
    Fixture f;
    {
        WriteUnitOfWork wuow(&f.opCtx);
        CHECK(f.engine.createRecordStore(&f.opCtx, "collection-0").isOK());
        CHECK_EQ(f.engine.createRecordStore(&f.opCtx, "index-1").code(), ErrorCodes::NamespaceExists);
        wuow.commit();
    }
    CHECK(f.engine.getAllIdents() == std::vector<std::string>({"collection-0", "index-1"}));
    CHECK(f.engine.getRecordStore("index-1") == nullptr);
    {
        WriteUnitOfWork wuow(&f.opCtx);
        CHECK(f.engine.dropIdent(&f.opCtx, "index-1").isOK());
        wuow.commit();
    }
    CHECK(f.engine.getSortedDataInterface("index-1") == nullptr);
}

} // namespace

int main() {
    testInsertAndScan();
    testSeek();
    testCursorSurvivesWrites();
    testDupKeyCheckAndFindLoc();
    testRollback();
    testEngineIdents();
    return testing::report("sorted_data_interface");
}
