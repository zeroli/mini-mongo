#include <string>

#include "check.hpp"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/bson/json.h"
#include "mongo/db/commands.h"
#include "mongo/db/service_entry_point.h"
#include "mongo/db/storage/ephemeral/ephemeral_kv_engine.h"

using namespace mongo;

namespace {

struct Fixture {
    ServiceContext service{std::make_unique<EphemeralKVEngine>()};
    ServiceEntryPoint entryPoint{&service};

    BSONObj run(const char* command, const char* db = "test") {
        return entryPoint.handleRequest(OpMsgRequest::fromDBAndBody(db, fromjson(command)));
    }

    // The reply without volatile fields, as a string.
    std::string runString(const char* command, const char* db = "test") {
        return run(command, db).toString();
    }
};

void testDispatchAndErrors() {
    Fixture f;
    CHECK_EQ(f.runString("{ping: 1}"), std::string("{ ok: 1.0 }"));
    CHECK_EQ(f.runString("{frobnicate: 1}"),
             std::string("{ ok: 0.0, errmsg: \"no such command: 'frobnicate'\", code: 59, codeName: \"CommandNotFound\" }"));
    CHECK_EQ(f.run("{ping: 1}", "bad.db")["codeName"].str(), std::string("InvalidNamespace"));

    OpMsgRequest withoutDb;
    withoutDb.body = fromjson("{ping: 1}");
    CHECK_EQ(f.entryPoint.handleRequest(withoutDb)["code"].numberInt(), 40571);

    const BSONObj hello = f.run("{isMaster: 1}");
    CHECK(hello["isWritablePrimary"].trueValue());
    CHECK_EQ(hello["maxBsonObjectSize"].numberInt(), 16 * 1024 * 1024);
    CHECK_EQ(hello["maxWireVersion"].numberInt(), 17);
    CHECK(f.run("{buildInfo: 1}")["version"].str().rfind("0.", 0) == 0);

    // Keep the reply alive: embeddedObject() points into its buffer.
    const BSONObj listCommands = f.run("{listCommands: 1}");
    const BSONObj commands = listCommands["commands"].embeddedObject();
    CHECK(commands.hasField("find"));
    CHECK(commands.hasField("hello"));
    CHECK(!commands.hasField("isMaster"));  // Aliases are not listed separately.
    CHECK(globalCommandRegistry().findCommand("isMaster") == globalCommandRegistry().findCommand("hello"));
}

void testWriteCommands() {
    Fixture f;
    CHECK_EQ(f.runString("{insert: 'c', documents: [{_id: 1, a: 1}, {_id: 2, a: 2}]}"), std::string("{ n: 2, ok: 1.0 }"));
    // Ordered: stop at the first error. The command still succeeds; the error is per statement.
    CHECK_EQ(f.runString("{insert: 'c', documents: [{_id: 3}, {_id: 1}, {_id: 4}]}"),
             std::string("{ n: 1, writeErrors: [ { index: 1, code: 11000, errmsg: \"E11000 duplicate key error "
                         "collection: test.c index: _id_ dup key: { _id: 1 }\" } ], ok: 1.0 }"));
    // Unordered: keep going.
    CHECK_EQ(f.run("{insert: 'c', documents: [{_id: 1}, {_id: 5}], ordered: false}")["n"].numberInt(), 1);

    // Document sequences carry the same data as the body array.
    OpMsgRequest sequence = OpMsgRequest::fromDBAndBody("test", fromjson("{insert: 'c'}"));
    sequence.sequences.push_back({"documents", {fromjson("{_id: 6}"), fromjson("{_id: 7}")}});
    CHECK_EQ(f.entryPoint.handleRequest(sequence)["n"].numberInt(), 2);
    sequence.body = fromjson("{insert: 'c', documents: [], $db: 'test'}");
    CHECK_EQ(f.entryPoint.handleRequest(sequence)["code"].numberInt(), 40413);

    CHECK_EQ(f.runString("{update: 'c', updates: [{q: {_id: 1}, u: {$inc: {a: 10}}}, "
                         "{q: {_id: 99}, u: {$set: {b: 1}}, upsert: true}, {q: {}, u: {$set: {z: 1}}, multi: true}]}"),
             std::string("{ n: 9, nModified: 8, upserted: [ { index: 1, _id: 99 } ], ok: 1.0 }"));
    CHECK_EQ(f.run("{update: 'c', updates: [{q: {_id: 1}, u: {$inc: {_id: 1}}}]}")["writeErrors"]
                 .embeddedObject()
                 .firstElement()
                 .embeddedObject()["code"]
                 .numberInt(),
             static_cast<int>(ErrorCodes::ImmutableField));
    CHECK_EQ(f.run("{update: 'c', updates: [{q: {}, u: [{$set: {x: 1}}]}]}")["writeErrors"]
                 .embeddedObject()
                 .firstElement()
                 .embeddedObject()["code"]
                 .numberInt(),
             static_cast<int>(ErrorCodes::NotImplemented));

    CHECK_EQ(f.runString("{delete: 'c', deletes: [{q: {a: {$gt: 5}}, limit: 0}]}"), std::string("{ n: 1, ok: 1.0 }"));
    CHECK_EQ(f.run("{delete: 'c', deletes: [{q: {}, limit: 5}]}")["writeErrors"]
                 .embeddedObject()
                 .firstElement()
                 .embeddedObject()["errmsg"]
                 .str(),
             std::string("The limit field in delete objects must be 0 or 1. Got 5"));
    CHECK_EQ(f.runString("{insert: 'c'}"),
             std::string("{ ok: 0.0, errmsg: \"BSON field 'insert.documents' is missing but a required field\", "
                         "code: 40414, codeName: \"Location40414\" }"));
    CHECK_EQ(f.run("{insert: 'c', documents: [], bogus: 1}")["errmsg"].str(),
             std::string("BSON field 'insert.bogus' is an unknown field."));
    CHECK_EQ(f.run("{insert: 5, documents: []}")["errmsg"].str(), std::string("collection name has invalid type int"));
}

void testFindAndCursors() {
    Fixture f;
    std::string docs = "{insert: 'c', documents: [";
    for (int i = 0; i < 5; ++i) {
        docs += (i ? "," : "") + std::string("{_id: ") + std::to_string(i) + "}";
    }
    f.run((docs + "]}").c_str());

    const BSONObj first = f.run("{find: 'c', filter: {_id: {$gte: 1}}, batchSize: 2}");
    const BSONObj cursor = first["cursor"].embeddedObject();
    CHECK_EQ(cursor["firstBatch"].embeddedObject().toString(), std::string("{ 0: { _id: 1 }, 1: { _id: 2 } }"));
    CHECK_EQ(cursor["ns"].str(), std::string("test.c"));
    const long long id = cursor["id"].numberLong();
    CHECK(id != 0);

    BSONObjBuilder getMore;
    getMore.append("getMore", id);
    getMore.append("collection", "c");
    getMore.append("batchSize", 1);
    const BSONObj next = f.entryPoint.handleRequest(OpMsgRequest::fromDBAndBody("test", getMore.obj()));
    CHECK_EQ(next["cursor"].embeddedObject()["nextBatch"].embeddedObject().toString(), std::string("{ 0: { _id: 3 } }"));
    CHECK_EQ(f.run("{getMore: 5, collection: 'c'}")["errmsg"].str(),
             std::string("BSON field 'getMore.getMore' is the wrong type 'int', expected type 'long'"));

    BSONArrayBuilder ids;
    ids.append(id);
    ids.append(12345LL);
    BSONObjBuilder kill;
    kill.append("killCursors", "c");
    kill.append("cursors", ids.arr());
    CHECK_EQ(f.entryPoint.handleRequest(OpMsgRequest::fromDBAndBody("test", kill.obj())).toString(),
             "{ cursorsKilled: [ " + std::to_string(id) +
                 " ], cursorsNotFound: [ 12345 ], cursorsAlive: [], cursorsUnknown: [], ok: 1.0 }");

    CHECK_EQ(f.run("{find: 'c', bogus: 1}")["code"].numberInt(), 40415);
    const BSONObj explain = f.run("{explain: {find: 'c', filter: {_id: 2}}, verbosity: 'executionStats'}");
    CHECK_EQ(explain["queryPlanner"].embeddedObject()["winningPlan"].embeddedObject()["stage"].str(), std::string("IDHACK"));
    CHECK_EQ(explain["executionStats"].embeddedObject()["nReturned"].numberInt(), 1);
    CHECK(!f.run("{explain: {find: 'c'}, verbosity: 'queryPlanner'}").hasField("executionStats"));
    CHECK_EQ(f.run("{explain: {update: 'c'}}")["codeName"].str(), std::string("NotImplemented"));
}

void testAggregateCountDistinct() {
    Fixture f;
    f.run("{insert: 'c', documents: [{_id: 1, t: ['a', 'b'], n: 1}, {_id: 2, t: 'a', n: 2}, {_id: 3, n: 3}]}");
    CHECK_EQ(f.run("{aggregate: 'c', pipeline: [{$group: {_id: null, s: {$sum: '$n'}}}], cursor: {}}")["cursor"]
                 .embeddedObject()["firstBatch"]
                 .embeddedObject()
                 .toString(),
             std::string("{ 0: { _id: null, s: 6 } }"));
    CHECK_EQ(f.run("{aggregate: 'c', pipeline: []}")["errmsg"].str(),
             std::string("The 'cursor' option is required, except for aggregate with the explain argument"));
    CHECK(f.run("{aggregate: 'c', pipeline: [], explain: true}").hasField("stages"));
    CHECK_EQ(f.runString("{count: 'c', query: {n: {$gte: 2}}}"), std::string("{ n: 2, ok: 1.0 }"));
    CHECK_EQ(f.runString("{count: 'c', skip: 1, limit: 1}"), std::string("{ n: 1, ok: 1.0 }"));
    CHECK_EQ(f.runString("{count: 'missing'}"), std::string("{ n: 0, ok: 1.0 }"));
    CHECK_EQ(f.runString("{distinct: 'c', key: 't'}"), std::string("{ values: [ \"a\", \"b\" ], ok: 1.0 }"));
    CHECK_EQ(f.runString("{distinct: 'c', key: 'n', query: {n: {$lt: 3}}}"), std::string("{ values: [ 1, 2 ], ok: 1.0 }"));
}

void testDatabaseAndIndexCommands() {
    Fixture f;
    CHECK_EQ(f.runString("{create: 'a'}"), std::string("{ ok: 1.0 }"));
    CHECK_EQ(f.run("{create: 'a'}")["codeName"].str(), std::string("NamespaceExists"));
    f.run("{insert: 'b', documents: [{_id: 1}]}");
    const BSONObj collections = f.run("{listCollections: 1, nameOnly: true}");
    CHECK_EQ(collections["cursor"].embeddedObject()["firstBatch"].embeddedObject().toString(),
             std::string("{ 0: { name: \"a\", type: \"collection\" }, 1: { name: \"b\", type: \"collection\" } }"));
    CHECK_EQ(collections["cursor"].embeddedObject()["ns"].str(), std::string("test.$cmd.listCollections"));
    CHECK_EQ(f.run("{listCollections: 1, filter: {name: 'b'}}")["cursor"]
                 .embeddedObject()["firstBatch"]
                 .embeddedObject()
                 .nFields(),
             1);

    CHECK_EQ(f.run("{listDatabases: 1}")["codeName"].str(), std::string("Unauthorized"));
    CHECK_EQ(f.run("{listDatabases: 1, nameOnly: true}", "admin")["databases"].embeddedObject().toString(),
             std::string("{ 0: { name: \"test\" } }"));

    CHECK_EQ(f.runString("{createIndexes: 'b', indexes: [{key: {x: 1}, name: 'x_1'}]}"),
             std::string("{ createdCollectionAutomatically: false, numIndexesBefore: 1, numIndexesAfter: 2, ok: 1.0 }"));
    CHECK_EQ(f.run("{listIndexes: 'b'}")["cursor"].embeddedObject()["firstBatch"].embeddedObject().nFields(), 2);
    CHECK_EQ(f.runString("{dropIndexes: 'b', index: 'x_1'}"), std::string("{ nIndexesWas: 2, ok: 1.0 }"));
    CHECK_EQ(f.run("{listIndexes: 'zz'}")["errmsg"].str(), std::string("ns does not exist: test.zz"));

    CHECK_EQ(f.runString("{drop: 'b'}"), std::string("{ nIndexesWas: 1, ns: \"test.b\", ok: 1.0 }"));
    CHECK_EQ(f.run("{drop: 'b'}")["codeName"].str(), std::string("NamespaceNotFound"));
    CHECK_EQ(f.runString("{dropDatabase: 1}"), std::string("{ dropped: \"test\", ok: 1.0 }"));
}

} // namespace

int main() {
    testDispatchAndErrors();
    testWriteCommands();
    testFindAndCursors();
    testAggregateCountDistinct();
    testDatabaseAndIndexCommands();
    return testing::report("commands");
}
