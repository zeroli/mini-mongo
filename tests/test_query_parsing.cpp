#include <string>

#include "check.hpp"
#include "mongo/bson/json.h"
#include "mongo/db/query/canonical_query.h"
#include "mongo/db/query/sort_pattern.h"

using namespace mongo;

namespace {

std::string sortKey(const char* spec, const char* doc) {
    return SortPattern::parse(fromjson(spec)).getValue().computeSortKey(fromjson(doc)).toString();
}

void testSortPatternParse() {
    const SortPattern pattern = SortPattern::parse(fromjson("{a: 1, 'b.c': -1}")).getValue();
    CHECK_EQ(pattern.parts().size(), 2u);
    CHECK(pattern.parts()[0].ascending);
    CHECK_EQ(pattern.parts()[1].path.dottedField(), std::string("b.c"));
    CHECK(!pattern.parts()[1].ascending);
    CHECK(SortPattern::parse(BSONObj()).getValue().empty());

    CHECK_EQ(SortPattern::parse(fromjson("{a: 2}")).getStatus().reason(),
             std::string("$sort key ordering must be 1 (for ascending) or -1 (for descending)"));
    CHECK_EQ(SortPattern::parse(fromjson("{a: 'asc'}")).getStatus().code(), ErrorCodes::BadValue);
    CHECK_EQ(SortPattern::parse(fromjson("{$a: 1}")).getStatus().code(), ErrorCodes::BadValue);
}

void testSortKeys() {
    CHECK_EQ(sortKey("{a: 1}", "{a: 5}"), std::string("{ : 5 }"));
    CHECK_EQ(sortKey("{a: 1}", "{}"), std::string("{ : null }"));
    // Arrays: ascending uses the smallest element, descending the largest.
    CHECK_EQ(sortKey("{a: 1}", "{a: [3, 1, 2]}"), std::string("{ : 1 }"));
    CHECK_EQ(sortKey("{a: -1}", "{a: [3, 1, 2]}"), std::string("{ : 3 }"));
    CHECK_EQ(sortKey("{a: 1}", "{a: []}"), std::string("{ : undefined }"));
    CHECK_EQ(sortKey("{'a.b': 1}", "{a: [{b: 'x'}, {b: 'c'}]}"), std::string("{ : \"c\" }"));
    CHECK_EQ(sortKey("{a: 1, b: -1}", "{b: 2, a: 'z'}"), std::string("{ : \"z\", : 2 }"));
}

void testCompareSortKeys() {
    const SortPattern pattern = SortPattern::parse(fromjson("{a: 1, b: -1}")).getValue();
    const BSONObj low = pattern.computeSortKey(fromjson("{a: 1, b: 9}"));
    const BSONObj high = pattern.computeSortKey(fromjson("{a: 1, b: 1}"));
    CHECK(pattern.compareSortKeys(low, high) < 0);
    CHECK(pattern.compareSortKeys(high, low) > 0);
    // Missing (null) sorts before numbers; an empty array (undefined) before null.
    const SortPattern ascending = SortPattern::parse(fromjson("{a: 1}")).getValue();
    const BSONObj missing = ascending.computeSortKey(fromjson("{}"));
    const BSONObj empty = ascending.computeSortKey(fromjson("{a: []}"));
    const BSONObj number = ascending.computeSortKey(fromjson("{a: -100}"));
    CHECK(ascending.compareSortKeys(empty, missing) < 0);
    CHECK(ascending.compareSortKeys(missing, number) < 0);
}

void testFindCommandParse() {
    const auto request = FindCommandRequest::parse(
        "shop", fromjson("{find: 'items', filter: {a: 1}, projection: {a: 1}, sort: {a: -1}, skip: 2, "
                         "limit: 5, batchSize: 10, singleBatch: true, $db: 'shop'}"));
    CHECK(request.isOK());
    const FindCommandRequest& value = request.getValue();
    CHECK_EQ(value.nss.ns(), std::string("shop.items"));
    CHECK_EQ(value.filter.toString(), std::string("{ a: 1 }"));
    CHECK_EQ(value.skip, 2LL);
    CHECK_EQ(*value.limit, 5LL);
    CHECK_EQ(*value.batchSize, 10LL);
    CHECK(value.singleBatch);
    CHECK(value.filter.isOwned());

    CHECK(!FindCommandRequest::parse("shop", fromjson("{find: 'items', limit: 0}")).getValue().limit);
    CHECK_EQ(FindCommandRequest::parse("shop", fromjson("{find: 'items', bogus: 1}")).getStatus().code(),
             static_cast<ErrorCodes::Error>(40415));
    CHECK_EQ(FindCommandRequest::parse("shop", fromjson("{find: 'items', filter: 1}")).getStatus().code(),
             ErrorCodes::TypeMismatch);
    CHECK_EQ(FindCommandRequest::parse("shop", fromjson("{find: 'items', skip: -1}")).getStatus().code(),
             static_cast<ErrorCodes::Error>(51024));
    CHECK_EQ(FindCommandRequest::parse("shop", fromjson("{find: 'items', limit: 1.5}")).getStatus().code(),
             ErrorCodes::TypeMismatch);
    CHECK_EQ(FindCommandRequest::parse("shop", fromjson("{find: 1}")).getStatus().code(), ErrorCodes::BadValue);
}

void testCanonicalQuery() {
    FindCommandRequest request;
    request.nss = NamespaceString("test.c");
    request.filter = fromjson("{a: {$gt: 1}}");
    request.sort = fromjson("{a: -1}");
    request.projection = fromjson("{a: 1}");
    request.limit = 5;
    const auto query = CanonicalQuery::canonicalize(request).getValue();
    CHECK_EQ(query->toString(),
             std::string("ns=test.c filter={ a: { $gt: 1 } } sort={ a: -1 } proj={ a: 1 } skip=0 limit=5"));
    CHECK(query->projection().has_value());

    request.filter = fromjson("{a: {$bad: 1}}");
    CHECK_EQ(CanonicalQuery::canonicalize(request).getStatus().code(), ErrorCodes::BadValue);
    request.filter = BSONObj();
    request.projection = fromjson("{a: 1, b: 0}");
    CHECK_EQ(CanonicalQuery::canonicalize(request).getStatus().code(), static_cast<ErrorCodes::Error>(31254));
    request.projection = BSONObj();
    request.sort = fromjson("{a: 0}");
    CHECK_EQ(CanonicalQuery::canonicalize(request).getStatus().code(), ErrorCodes::BadValue);
}

} // namespace

int main() {
    testSortPatternParse();
    testSortKeys();
    testCompareSortKeys();
    testFindCommandParse();
    testCanonicalQuery();
    return testing::report("query_parsing");
}
