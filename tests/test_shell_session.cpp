#include <string>

#include "check.hpp"
#include "mongo/db/storage/ephemeral/ephemeral_kv_engine.h"
#include "mongo/shell/shell_session.h"

using namespace mongo;

namespace {

struct Shell {
    ServiceContext service{std::make_unique<EphemeralKVEngine>()};
    ShellSession session{&service};

    std::string run(std::string_view statement) {
        return session.execute(statement);
    }
};

void testDatabaseSwitching() {
    Shell shell;
    CHECK_EQ(shell.run("db"), std::string("test"));
    CHECK_EQ(shell.run("use shop"), std::string("switched to db shop"));
    CHECK_EQ(shell.run("db.getName()"), std::string("shop"));
    CHECK_EQ(shell.run("use bad.name"),
             std::string("MongoServerError[InvalidNamespace]: Invalid database name: bad.name"));
    CHECK_EQ(shell.run("  ;  "), std::string());
}

void testInsertAndFind() {
    Shell shell;
    CHECK_EQ(shell.run("db.users.insertOne({_id: 1, name: 'Alice', tags: ['a', 'b']});"),
             std::string("{ acknowledged: true, insertedId: 1 }"));
    CHECK_EQ(shell.run("db.users.insertMany([{_id: 2, name: 'Bob'}, {_id: 3, age: 30}])"),
             std::string("{ acknowledged: true, insertedIds: { 0: 2, 1: 3 } }"));
    CHECK_EQ(shell.run("db.users.find()"),
             std::string("{ _id: 1, name: \"Alice\", tags: [ \"a\", \"b\" ] }\n"
                         "{ _id: 2, name: \"Bob\" }\n"
                         "{ _id: 3, age: 30 }"));
    CHECK_EQ(shell.run("db.users.find({})"), shell.run("db.users.find()"));
    CHECK_EQ(shell.run("db.users.countDocuments()"), std::string("3"));
    CHECK_EQ(shell.run("db.users.findOne()"), std::string("{ _id: 1, name: \"Alice\", tags: [ \"a\", \"b\" ] }"));
    CHECK_EQ(shell.run("db.users.findOne({_id: 2})"), std::string("{ _id: 2, name: \"Bob\" }"));
    CHECK_EQ(shell.run("db.users.findOne({_id: 99})"), std::string("null"));

    const std::string generated = shell.run("db.users.insertOne({x: 1})");
    CHECK(generated.find("insertedId: ObjectId('") != std::string::npos);
}

void testErrors() {
    Shell shell;
    shell.run("db.users.insertOne({_id: 1})");
    CHECK_EQ(shell.run("db.users.insertOne({_id: 1})"),
             std::string("MongoServerError[DuplicateKey]: E11000 duplicate key error collection: "
                         "test.users index: _id_ dup key: { _id: 1 }"));
    CHECK_EQ(shell.run("db.users.insertMany([{_id: 5}, {_id: 1}, {_id: 6}])"),
             std::string("MongoServerError[DuplicateKey]: insertMany inserted 1 document(s) before failing "
                         ":: caused by :: E11000 duplicate key error collection: test.users index: _id_ "
                         "dup key: { _id: 1 }"));
    // Ordered insertMany keeps what was inserted before the failure.
    CHECK_EQ(shell.run("db.users.countDocuments()"), std::string("2"));
    CHECK_EQ(shell.run("db.users.insertOne({_id: [1]})"),
             std::string("MongoServerError[InvalidIdField]: The '_id' value cannot be of type array"));
    CHECK_EQ(shell.run("db.users.find({a: {$bogus: 1}})"),
             std::string("MongoServerError[BadValue]: unknown operator: $bogus"));
    CHECK_EQ(shell.run("db.users.insertOne(5)"),
             std::string("MongoServerError[TypeMismatch]: insertOne argument 0 must be an object"));
    CHECK_EQ(shell.run("db.users.insertOne({a: })").substr(0, 13), std::string("SyntaxError: "));
    CHECK_EQ(shell.run("db.users.frobnicate()"), std::string("SyntaxError: db.users.frobnicate is not a function"));
    CHECK_EQ(shell.run("select * from users"),
             std::string("SyntaxError: unrecognized statement: select * from users (try 'help')"));
}

void testDeleteAndDrop() {
    Shell shell;
    shell.run("db.c.insertMany([{_id: 1}, {_id: 2}])");
    CHECK_EQ(shell.run("db.c.deleteOne({_id: 1})"), std::string("{ acknowledged: true, deletedCount: 1 }"));
    CHECK_EQ(shell.run("db.c.deleteOne({_id: 1})"), std::string("{ acknowledged: true, deletedCount: 0 }"));
    CHECK_EQ(shell.run("db.c.find()"), std::string("{ _id: 2 }"));
    CHECK_EQ(shell.run("db.c.drop()"), std::string("true"));
    CHECK_EQ(shell.run("db.c.drop()"), std::string("false"));
    CHECK_EQ(shell.run("db.c.find()"), std::string());
}

void testCollectionsAndDatabases() {
    Shell shell;
    CHECK_EQ(shell.run("db.createCollection('orders')"), std::string("{ ok: 1 }"));
    CHECK_EQ(shell.run("db.createCollection('orders')"),
             std::string("MongoServerError[NamespaceExists]: Collection test.orders already exists."));
    shell.run("db.a.b.insertOne({_id: 1})");
    CHECK_EQ(shell.run("show collections"), std::string("a.b\norders"));
    CHECK_EQ(shell.run("db.getCollectionNames()"), std::string("[ \"a.b\", \"orders\" ]"));
    CHECK_EQ(shell.run("db.a.b.find()"), std::string("{ _id: 1 }"));

    shell.run("use shop");
    shell.run("db.items.insertOne({_id: 1})");
    CHECK_EQ(shell.run("show dbs"), std::string("shop\ntest"));
    CHECK_EQ(shell.run("show collections"), std::string("items"));
    CHECK_EQ(shell.run("db.dropDatabase()"), std::string("{ ok: 1, dropped: \"shop\" }"));
    CHECK_EQ(shell.run("show dbs"), std::string("test"));
}

void testFilters() {
    Shell shell;
    shell.run("db.p.insertMany([{_id: 1, name: 'Ann', age: 31, tags: ['a', 'b']}, "
              "{_id: 2, name: 'Bob', age: 25, tags: ['b']}, {_id: 3, name: 'Cy', age: 40}])");
    CHECK_EQ(shell.run("db.p.find({age: {$gt: 30}})"),
             std::string("{ _id: 1, name: \"Ann\", age: 31, tags: [ \"a\", \"b\" ] }\n"
                         "{ _id: 3, name: \"Cy\", age: 40 }"));
    CHECK_EQ(shell.run("db.p.findOne({tags: 'b'})"),
             std::string("{ _id: 1, name: \"Ann\", age: 31, tags: [ \"a\", \"b\" ] }"));
    CHECK_EQ(shell.run("db.p.countDocuments({tags: {$exists: false}})"), std::string("1"));
    CHECK_EQ(shell.run("db.p.countDocuments({$or: [{name: /^a/i}, {age: {$lt: 30}}]})"), std::string("2"));
    CHECK_EQ(shell.run("db.p.deleteMany({age: {$gte: 30}})"), std::string("{ acknowledged: true, deletedCount: 2 }"));
    CHECK_EQ(shell.run("db.p.find()"), std::string("{ _id: 2, name: \"Bob\", age: 25, tags: [ \"b\" ] }"));
}

void testExit() {
    Shell shell;
    CHECK(!shell.session.exitRequested());
    shell.run("exit");
    CHECK(shell.session.exitRequested());
}

} // namespace

int main() {
    testDatabaseSwitching();
    testInsertAndFind();
    testErrors();
    testDeleteAndDrop();
    testCollectionsAndDatabases();
    testFilters();
    testExit();
    return testing::report("shell_session");
}
