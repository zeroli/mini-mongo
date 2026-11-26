#include <string>

#include "check.hpp"
#include "mongo/db/namespace_string.h"

using namespace mongo;

namespace {

void testParts() {
    const NamespaceString nss("test.users");
    CHECK_EQ(nss.db(), std::string_view("test"));
    CHECK_EQ(nss.coll(), std::string_view("users"));
    CHECK_EQ(nss.ns(), std::string("test.users"));
    CHECK(nss.isValid());

    // Only the first dot separates database and collection.
    const NamespaceString dotted("shop.orders.2024");
    CHECK_EQ(dotted.db(), std::string_view("shop"));
    CHECK_EQ(dotted.coll(), std::string_view("orders.2024"));

    const NamespaceString fromParts("shop", "orders");
    CHECK_EQ(fromParts.ns(), std::string("shop.orders"));
    CHECK(NamespaceString("shop", "orders") == NamespaceString("shop.orders"));

    const NamespaceString dbOnly("admin");
    CHECK_EQ(dbOnly.db(), std::string_view("admin"));
    CHECK(dbOnly.coll().empty());
    CHECK(!dbOnly.isValid());
}

void testDatabaseNames() {
    CHECK(NamespaceString::validDBName("test"));
    CHECK(NamespaceString::validDBName("my_db-1"));
    CHECK(!NamespaceString::validDBName(""));
    CHECK(!NamespaceString::validDBName("a.b"));
    CHECK(!NamespaceString::validDBName("a b"));
    CHECK(!NamespaceString::validDBName("a$b"));
    CHECK(!NamespaceString::validDBName("a/b"));
    CHECK(!NamespaceString::validDBName("a\\b"));
    CHECK(!NamespaceString::validDBName("a\"b"));
    CHECK(!NamespaceString::validDBName(std::string_view("a\0b", 3)));
    CHECK(NamespaceString::validDBName(std::string(63, 'x')));
    CHECK(!NamespaceString::validDBName(std::string(64, 'x')));
}

void testCollectionNames() {
    CHECK(NamespaceString::validCollectionName("users"));
    CHECK(NamespaceString::validCollectionName("a.b"));
    CHECK(!NamespaceString::validCollectionName(""));
    CHECK(!NamespaceString::validCollectionName(".a"));
    CHECK(!NamespaceString::validCollectionName("a$b"));
    CHECK(!NamespaceString::validCollectionName(std::string_view("a\0b", 3)));
}

void testSystem() {
    CHECK(NamespaceString("test.system.users").isSystem());
    CHECK(!NamespaceString("test.systemx").isSystem());
    CHECK(!NamespaceString("system.users").isSystem());
}

} // namespace

int main() {
    testParts();
    testDatabaseNames();
    testCollectionNames();
    testSystem();
    return testing::report("namespace_string");
}
