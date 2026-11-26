#include <string>

#include "check.hpp"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/bson/json.h"
#include "mongo/db/catalog/create_collection.h"
#include "mongo/db/dbhelpers.h"
#include "mongo/db/query/find.h"
#include "mongo/db/service_context.h"
#include "mongo/db/storage/ephemeral/ephemeral_kv_engine.h"

using namespace mongo;

namespace {

const NamespaceString kNss("test.c");

struct Fixture {
    ServiceContext service{std::make_unique<EphemeralKVEngine>()};

    explicit Fixture(int numDocs) {
        auto opCtx = service.makeOperationContext();
        for (int i = 0; i < numDocs; ++i) {
            uassertStatusOK(Helpers::insert(opCtx.get(), kNss, BSON("_id" << i)));
        }
    }

    // Each command gets its own OperationContext, as it would on a real server.
    StatusWith<CursorResponse> find(FindCommandRequest request) {
        auto opCtx = service.makeOperationContext();
        request.nss = kNss;
        return runFind(opCtx.get(), request);
    }

    StatusWith<CursorResponse> getMore(long long cursorId, std::optional<long long> batchSize = std::nullopt,
                                       const NamespaceString& nss = kNss) {
        auto opCtx = service.makeOperationContext();
        return runGetMore(opCtx.get(), nss, cursorId, batchSize);
    }

    std::size_t openCursors() {
        return service.getCursorManager()->numOpenCursors();
    }
};

std::string ids(const CursorResponse& response) {
    std::string out;
    for (const BSONObj& doc : response.batch) {
        out += (out.empty() ? "" : ",") + doc["_id"].toString(false);
    }
    return out;
}

void testDefaultFirstBatch() {
    Fixture f(150);
    const CursorResponse first = f.find({}).getValue();
    CHECK_EQ(first.batch.size(), 101u);
    CHECK(first.cursorId != 0);
    CHECK_EQ(f.openCursors(), 1u);

    // getMore without a batch size returns everything that is left.
    const CursorResponse rest = f.getMore(first.cursorId).getValue();
    CHECK_EQ(rest.batch.size(), 49u);
    CHECK_EQ(rest.batch.front()["_id"].Int(), 101);
    CHECK_EQ(rest.cursorId, 0LL);
    CHECK_EQ(f.openCursors(), 0u);
}

void testBatches() {
    Fixture f(7);
    FindCommandRequest request;
    request.batchSize = 3;
    const CursorResponse first = f.find(request).getValue();
    CHECK_EQ(ids(first), std::string("0,1,2"));
    const CursorResponse second = f.getMore(first.cursorId, 3).getValue();
    CHECK_EQ(ids(second), std::string("3,4,5"));
    CHECK_EQ(second.cursorId, first.cursorId);
    const CursorResponse third = f.getMore(first.cursorId, 3).getValue();
    CHECK_EQ(ids(third), std::string("6"));
    CHECK_EQ(third.cursorId, 0LL);
    CHECK_EQ(f.getMore(first.cursorId).getStatus().code(), ErrorCodes::CursorNotFound);
}

void testSmallResultClosesCursor() {
    Fixture f(3);
    const CursorResponse response = f.find({}).getValue();
    CHECK_EQ(response.batch.size(), 3u);
    CHECK_EQ(response.cursorId, 0LL);
    CHECK_EQ(f.openCursors(), 0u);
}

void testExactBatchLeavesEmptyCursor() {
    Fixture f(4);
    FindCommandRequest request;
    request.batchSize = 4;
    // The plan cannot know it is exhausted until it tries to read past the last document.
    const CursorResponse first = f.find(request).getValue();
    CHECK(first.cursorId != 0);
    const CursorResponse last = f.getMore(first.cursorId).getValue();
    CHECK(last.batch.empty());
    CHECK_EQ(last.cursorId, 0LL);
}

void testLimitAndSingleBatch() {
    Fixture f(10);
    FindCommandRequest limited;
    limited.limit = 4;
    limited.batchSize = 2;
    const CursorResponse first = f.find(limited).getValue();
    CHECK_EQ(ids(first), std::string("0,1"));
    const CursorResponse second = f.getMore(first.cursorId).getValue();
    CHECK_EQ(ids(second), std::string("2,3"));
    CHECK_EQ(second.cursorId, 0LL);

    FindCommandRequest single;
    single.batchSize = 2;
    single.singleBatch = true;
    const CursorResponse only = f.find(single).getValue();
    CHECK_EQ(ids(only), std::string("0,1"));
    CHECK_EQ(only.cursorId, 0LL);
    CHECK_EQ(f.openCursors(), 0u);
}

void testBatchSizeZero() {
    Fixture f(2);
    FindCommandRequest request;
    request.batchSize = 0;
    const CursorResponse first = f.find(request).getValue();
    CHECK(first.batch.empty());
    CHECK(first.cursorId != 0);
    CHECK_EQ(ids(f.getMore(first.cursorId).getValue()), std::string("0,1"));
}

void testCursorSeesLaterInserts() {
    Fixture f(3);
    FindCommandRequest request;
    request.batchSize = 2;
    const CursorResponse first = f.find(request).getValue();
    {
        auto opCtx = f.service.makeOperationContext();
        uassertStatusOK(Helpers::insert(opCtx.get(), kNss, BSON("_id" << 99)));
    }
    // A collection scan continues in RecordId order, so documents appended meanwhile show up.
    CHECK_EQ(ids(f.getMore(first.cursorId).getValue()), std::string("2,99"));
}

void testWrongNamespace() {
    Fixture f(5);
    FindCommandRequest request;
    request.batchSize = 1;
    const CursorResponse first = f.find(request).getValue();
    CHECK_EQ(f.getMore(first.cursorId, std::nullopt, NamespaceString("test.other")).getStatus().code(),
             ErrorCodes::Unauthorized);
    // The cursor survives a rejected getMore.
    CHECK_EQ(f.openCursors(), 1u);
}

void testDropKillsCursor() {
    Fixture f(5);
    FindCommandRequest request;
    request.batchSize = 1;
    const CursorResponse first = f.find(request).getValue();
    {
        auto opCtx = f.service.makeOperationContext();
        CHECK(dropCollection(opCtx.get(), kNss).isOK());
    }
    const Status status = f.getMore(first.cursorId).getStatus();
    CHECK_EQ(status.code(), ErrorCodes::QueryPlanKilled);
    CHECK(status.reason().find("Executor error during getMore :: caused by :: collection dropped") == 0);
    CHECK_EQ(f.openCursors(), 0u);
}

void testKillCursor() {
    Fixture f(5);
    FindCommandRequest request;
    request.batchSize = 1;
    const CursorResponse first = f.find(request).getValue();
    auto opCtx = f.service.makeOperationContext();
    CHECK(killCursor(opCtx.get(), first.cursorId));
    CHECK(!killCursor(opCtx.get(), first.cursorId));
    CHECK_EQ(f.getMore(first.cursorId).getStatus().code(), ErrorCodes::CursorNotFound);
}

void testErrors() {
    Fixture f(2);
    FindCommandRequest badFilter;
    badFilter.filter = fromjson("{$bad: 1}");
    CHECK_EQ(f.find(badFilter).getStatus().code(), ErrorCodes::BadValue);
    FindCommandRequest badProjection;
    badProjection.projection = fromjson("{a: 1, b: 0}");
    CHECK_EQ(f.find(badProjection).getStatus().code(), static_cast<ErrorCodes::Error>(31254));
}

void testResponseFormat() {
    CursorResponse response;
    response.nss = kNss;
    response.cursorId = 42;
    response.batch.push_back(fromjson("{_id: 1}"));
    CHECK_EQ(response.toBSON(true).toString(),
             std::string("{ cursor: { firstBatch: [ { _id: 1 } ], id: 42, ns: \"test.c\" }, ok: 1.0 }"));
    CHECK_EQ(response.toBSON(false).toString(),
             std::string("{ cursor: { nextBatch: [ { _id: 1 } ], id: 42, ns: \"test.c\" }, ok: 1.0 }"));
}

} // namespace

int main() {
    testDefaultFirstBatch();
    testBatches();
    testSmallResultClosesCursor();
    testExactBatchLeavesEmptyCursor();
    testLimitAndSingleBatch();
    testBatchSizeZero();
    testCursorSeesLaterInserts();
    testWrongNamespace();
    testDropKillsCursor();
    testKillCursor();
    testErrors();
    testResponseFormat();
    return testing::report("find_cursor");
}
