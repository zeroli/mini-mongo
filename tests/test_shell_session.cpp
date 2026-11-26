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

void testCursorsAndModifiers() {
    Shell shell;
    std::string docs = "db.n.insertMany([";
    for (int i = 0; i < 25; ++i) {
        docs += (i ? "," : "") + std::string("{_id: ") + std::to_string(i) + ", v: " + std::to_string(i % 5) + "}";
    }
    shell.run(docs + "])");

    const std::string firstPage = shell.run("db.n.find({}, {_id: 1})");
    CHECK(firstPage.find("{ _id: 19 }\nType \"it\" for more") != std::string::npos);
    CHECK(firstPage.find("{ _id: 20 }") == std::string::npos);
    CHECK_EQ(shell.run("it"), std::string("{ _id: 20 }\n{ _id: 21 }\n{ _id: 22 }\n{ _id: 23 }\n{ _id: 24 }"));
    CHECK_EQ(shell.run("it"), std::string("no cursor"));

    CHECK_EQ(shell.run("db.n.find({v: 4}, {v: 0}).sort({_id: -1}).skip(1).limit(2)"),
             std::string("{ _id: 19 }\n{ _id: 14 }"));
    CHECK_EQ(shell.run("db.n.find().sort({v: -1, _id: 1}).limit(3)"),
             std::string("{ _id: 4, v: 4 }\n{ _id: 9, v: 4 }\n{ _id: 14, v: 4 }"));
    CHECK_EQ(shell.run("db.n.find().batchSize(2).limit(-3)"), std::string("{ _id: 0, v: 0 }\n{ _id: 1, v: 1 }"));
    CHECK_EQ(shell.run("db.n.findOne({v: 3}, {_id: 0})"), std::string("{ v: 3 }"));

    const std::string explain = shell.run("db.n.find({v: 1}).sort({v: -1}).limit(2).explain()");
    CHECK(explain.find("nReturned: 2") != std::string::npos);
    CHECK(explain.find("stage: \"LIMIT\"") != std::string::npos);
    CHECK(explain.find("stage: \"COLLSCAN\"") != std::string::npos);
    CHECK(explain.find("rejectedPlans: []") != std::string::npos);

    CHECK_EQ(shell.run("db.n.find().sort({v: 2})"),
             std::string("MongoServerError[BadValue]: $sort key ordering must be 1 (for ascending) or -1 (for descending)"));
    CHECK_EQ(shell.run("db.n.find().frob()"), std::string("SyntaxError: cursor.frob is not a function"));
    CHECK_EQ(shell.run("db.n.insertOne({a: 1}).limit(1)"),
             std::string("SyntaxError: chained calls are only supported after find()"));
    CHECK_EQ(shell.run("db.n.find({s: ')'}).limit(1)"), std::string());
}

void testUpdates() {
    Shell shell;
    shell.run("db.u.insertMany([{_id: 1, n: 1, tags: ['a']}, {_id: 2, n: 1}])");
    CHECK_EQ(shell.run("db.u.updateOne({n: 1}, {$inc: {n: 1}, $push: {tags: 'b'}})"),
             std::string("{ acknowledged: true, insertedId: null, matchedCount: 1, modifiedCount: 1, upsertedCount: 0 }"));
    CHECK_EQ(shell.run("db.u.updateMany({}, {$set: {seen: true}})"),
             std::string("{ acknowledged: true, insertedId: null, matchedCount: 2, modifiedCount: 2, upsertedCount: 0 }"));
    CHECK_EQ(shell.run("db.u.replaceOne({_id: 2}, {only: 'this'})"),
             std::string("{ acknowledged: true, insertedId: null, matchedCount: 1, modifiedCount: 1, upsertedCount: 0 }"));
    CHECK_EQ(shell.run("db.u.updateOne({_id: 3}, {$set: {x: 1}}, {upsert: true})"),
             std::string("{ acknowledged: true, insertedId: 3, matchedCount: 0, modifiedCount: 0, upsertedCount: 1 }"));
    CHECK_EQ(shell.run("db.u.find()"),
             std::string("{ _id: 1, n: 2, tags: [ \"a\", \"b\" ], seen: true }\n"
                         "{ _id: 2, only: \"this\" }\n"
                         "{ _id: 3, x: 1 }"));
    CHECK_EQ(shell.run("db.u.updateOne({_id: 1}, {n: 5})"),
             std::string("MongoInvalidArgumentError: Update document requires atomic operators"));
    CHECK_EQ(shell.run("db.u.replaceOne({_id: 1}, {$set: {n: 5}})"),
             std::string("MongoInvalidArgumentError: Replacement document must not contain atomic operators"));
    CHECK_EQ(shell.run("db.u.updateOne({_id: 1}, {$inc: {tags: 1}})"),
             std::string("MongoServerError[TypeMismatch]: Cannot apply $inc to a value of non-numeric type. {_id: 1} "
                         "has the field 'tags' of non-numeric type array"));
    CHECK_EQ(shell.run("db.u.deleteMany({seen: true})"), std::string("{ acknowledged: true, deletedCount: 1 }"));
}

void testIndexes() {
    Shell shell;
    shell.run("db.p.insertMany([{_id: 1, sku: 'a'}, {_id: 2, sku: 'b'}])");
    CHECK_EQ(shell.run("db.p.createIndex({sku: 1}, {unique: true})"), std::string("sku_1"));
    CHECK_EQ(shell.run("db.p.createIndexes([{a: 1, b: -1}, {c: 1}])"), std::string("[ \"a_1_b_-1\", \"c_1\" ]"));
    CHECK_EQ(shell.run("db.p.getIndexes()"),
             std::string("[ { v: 2, key: { _id: 1 }, name: \"_id_\" }, "
                         "{ v: 2, key: { sku: 1 }, name: \"sku_1\", unique: true }, "
                         "{ v: 2, key: { a: 1, b: -1 }, name: \"a_1_b_-1\" }, { v: 2, key: { c: 1 }, name: \"c_1\" } ]"));
    CHECK_EQ(shell.run("db.p.insertOne({sku: 'a'})"),
             std::string("MongoServerError[DuplicateKey]: E11000 duplicate key error collection: test.p index: sku_1 "
                         "dup key: { sku: \"a\" }"));
    const std::string explain = shell.run("db.p.find({sku: 'b'}).explain()");
    CHECK(explain.find("winningPlan: { stage: \"FETCH\", inputStage: { stage: \"IXSCAN\", keyPattern: { sku: 1 }, "
                       "indexName: \"sku_1\", isMultiKey: false, direction: \"forward\", "
                       "indexBounds: { sku: [ \"[\"b\", \"b\"]\" ] } } }") != std::string::npos);
    CHECK_EQ(shell.run("db.p.find({sku: {$gt: 'a'}}).hint({$natural: 1})"), std::string("{ _id: 2, sku: \"b\" }"));
    CHECK_EQ(shell.run("db.p.find().hint('nope')"),
             std::string("MongoServerError[BadValue]: error processing query: planner returned error :: caused by "
                         ":: hint provided does not correspond to an existing index"));
    CHECK_EQ(shell.run("db.p.dropIndex('c_1')"), std::string("{ nIndexesWas: 4, ok: 1 }"));
    CHECK_EQ(shell.run("db.p.dropIndex({a: 1, b: -1})"), std::string("{ nIndexesWas: 3, ok: 1 }"));
    CHECK_EQ(shell.run("db.p.dropIndex('_id_')"), std::string("MongoServerError[InvalidOptions]: cannot drop _id index"));
    CHECK_EQ(shell.run("db.p.dropIndexes()"),
             std::string("{ nIndexesWas: 2, msg: \"non-_id indexes dropped for collection\", ok: 1 }"));
    CHECK_EQ(shell.run("db.missing.getIndexes()"),
             std::string("MongoServerError[NamespaceNotFound]: ns does not exist: test.missing"));
}

void testAggregate() {
    Shell shell;
    shell.run("db.o.insertMany([{_id: 1, item: 'a', qty: 2}, {_id: 2, item: 'b', qty: 5}, {_id: 3, item: 'a', qty: 7}])");
    CHECK_EQ(shell.run("db.o.aggregate([{$group: {_id: '$item', total: {$sum: '$qty'}}}, {$sort: {total: -1}}])"),
             std::string("{ _id: \"a\", total: 9 }\n{ _id: \"b\", total: 5 }"));
    CHECK_EQ(shell.run("db.o.countDocuments({item: 'a'})"), std::string("2"));
    CHECK_EQ(shell.run("db.o.countDocuments({item: 'z'})"), std::string("0"));
    const std::string explain = shell.run("db.o.aggregate([{$match: {qty: 5}}, {$count: 'n'}], {explain: true})");
    CHECK(explain.find("{ $group: { _id: null, n: { $sum: 1 } } }, { $project: { _id: 0 } }") != std::string::npos);
    CHECK_EQ(shell.run("db.o.aggregate([{$bogus: 1}])"),
             std::string("MongoServerError[Location40324]: Unrecognized pipeline stage name: '$bogus'"));
    CHECK_EQ(shell.run("db.o.aggregate([], {cursor: {}})"),
             std::string("MongoServerError[Location40415]: BSON field 'aggregate.cursor' is an unknown field."));
}

void testRunCommand() {
    Shell shell;
    CHECK_EQ(shell.run("db.runCommand('ping')"), std::string("{ ok: 1 }"));
    shell.run("db.c.insertOne({_id: 1, a: [1, 2]})");
    CHECK_EQ(shell.run("db.runCommand({distinct: 'c', key: 'a'})"), std::string("{ values: [ 1, 2 ], ok: 1 }"));
    CHECK_EQ(shell.run("db.runCommand({count: 'c'})"), std::string("{ n: 1, ok: 1 }"));
    CHECK_EQ(shell.run("db.runCommand({listDatabases: 1})"),
             std::string("MongoServerError[Unauthorized]: listDatabases may only be run against the admin database."));
    CHECK_EQ(shell.run("db.adminCommand({listDatabases: 1, nameOnly: true})"),
             std::string("{ databases: [ { name: \"test\" } ], ok: 1 }"));
    CHECK_EQ(shell.run("db.runCommand({nope: 1})"), std::string("MongoServerError[CommandNotFound]: no such command: 'nope'"));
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
    testCursorsAndModifiers();
    testUpdates();
    testIndexes();
    testAggregate();
    testRunCommand();
    testExit();
    return testing::report("shell_session");
}
