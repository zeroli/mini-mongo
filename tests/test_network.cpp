#include <string>
#include <thread>
#include <vector>

#include "check.hpp"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/bson/json.h"
#include "mongo/client/dbclient_connection.h"
#include "mongo/db/storage/ephemeral/ephemeral_kv_engine.h"
#include "mongo/rpc/op_msg.h"
#include "mongo/shell/shell_session.h"
#include "mongo/transport/message_io.h"
#include "mongo/transport/transport_server.h"

using namespace mongo;

namespace {

// A server on a free port of 127.0.0.1.
struct Fixture {
    ServiceContext service{std::make_unique<EphemeralKVEngine>()};
    TransportServer server{&service, "127.0.0.1", 0};

    Fixture() {
        server.start();
    }

    std::unique_ptr<DBClientConnection> connect() {
        return DBClientConnection::connect("127.0.0.1", server.port(), "test");
    }

    Socket rawSocket() {
        return Socket::connect("127.0.0.1", server.port());
    }
};

void testHandshakeAndCommands() {
    Fixture f;
    auto client = f.connect();
    CHECK(client->helloReply()["isWritablePrimary"].trueValue());
    CHECK_EQ(client->helloReply()["maxWireVersion"].numberInt(), 17);
    CHECK_EQ(client->runCommandChecked("test", fromjson("{ping: 1}")).toString(), std::string("{ ok: 1.0 }"));
    CHECK_EQ(client->runCommandChecked("test", fromjson("{insert: 'c', documents: [{_id: 1}, {_id: 2}]}"))["n"].numberInt(),
             2);
    const BSONObj found = client->runCommandChecked("test", fromjson("{find: 'c', filter: {_id: 2}}"));
    CHECK_EQ(found["cursor"].embeddedObject()["firstBatch"].embeddedObject().toString(), std::string("{ 0: { _id: 2 } }"));
    // Errors come back as replies, not as broken connections.
    CHECK_EQ(client->runCommand(OpMsgRequest::fromDBAndBody("test", fromjson("{nope: 1}")))["code"].numberInt(), 59);
    CHECK_EQ(client->runCommandChecked("test", fromjson("{ping: 1}"))["ok"].numberInt(), 1);
}

void testShellOverNetwork() {
    Fixture f;
    ShellSession shell(f.connect());
    std::string docs = "db.n.insertMany([";
    for (int i = 0; i < 25; ++i) {
        docs += (i ? "," : "") + std::string("{_id: ") + std::to_string(i) + "}";
    }
    CHECK(shell.execute(docs + "])").find("acknowledged: true") != std::string::npos);
    const std::string firstPage = shell.execute("db.n.find()");
    CHECK(firstPage.find("Type \"it\" for more") != std::string::npos);
    CHECK_EQ(shell.execute("it"), std::string("{ _id: 20 }\n{ _id: 21 }\n{ _id: 22 }\n{ _id: 23 }\n{ _id: 24 }"));
    CHECK_EQ(shell.execute("db.n.countDocuments({_id: {$lt: 5}})"), std::string("5"));
    CHECK_EQ(shell.execute("show collections"), std::string("n"));
}

void testConcurrentClients() {
    Fixture f;
    constexpr int kClients = 4;
    constexpr int kInsertsPerClient = 50;
    std::vector<std::thread> threads;
    for (int c = 0; c < kClients; ++c) {
        threads.emplace_back([&f, c] {
            auto client = f.connect();
            for (int i = 0; i < kInsertsPerClient; ++i) {
                BSONObjBuilder doc;
                doc.append("_id", c * 1000 + i);
                BSONArrayBuilder documents;
                documents.append(doc.obj());
                client->runCommandChecked("test", BSON("insert" << "c" << "documents" << documents.arr()));
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    auto client = f.connect();
    CHECK_EQ(client->runCommandChecked("test", fromjson("{count: 'c'}"))["n"].numberInt(), kClients * kInsertsPerClient);
}

void testMoreToCome() {
    Fixture f;
    Socket socket = f.rawSocket();
    // Fire-and-forget insert: the server must not answer it.
    Message insert = op_msg::serialize(fromjson("{insert: 'c', documents: [{_id: 1}], $db: 'test'}"), {}, op_msg::kMoreToCome);
    insert.setRequestId(1);
    sendMessage(socket, insert);
    Message ping = op_msg::serialize(fromjson("{count: 'c', $db: 'test'}"));
    ping.setRequestId(2);
    sendMessage(socket, ping);
    const auto reply = recvMessage(socket);
    CHECK(reply.has_value());
    CHECK_EQ(reply->responseTo(), 2);
    CHECK_EQ(op_msg::parse(*reply).body["n"].numberInt(), 1);
}

void testChecksummedRequest() {
    Fixture f;
    Socket socket = f.rawSocket();
    Message ping = op_msg::serialize(fromjson("{ping: 1, $db: 'admin'}"), {}, op_msg::kChecksumPresent);
    ping.setRequestId(9);
    op_msg::refreshChecksum(ping);
    sendMessage(socket, ping);
    const auto reply = recvMessage(socket);
    CHECK(reply.has_value());
    CHECK_EQ(reply->responseTo(), 9);
}

void testBadMessagesCloseTheConnection() {
    Fixture f;
    {
        // A length below the header size.
        Socket socket = f.rawSocket();
        std::string header(16, '\0');
        header[0] = 5;
        socket.sendAll(header);
        CHECK(!recvMessage(socket).has_value());
    }
    {
        // Legacy OP_QUERY is no longer served.
        Socket socket = f.rawSocket();
        sendMessage(socket, Message::make(dbQuery, std::string(20, '\0')));
        CHECK(!recvMessage(socket).has_value());
    }
    {
        // An OP_MSG without a body.
        Socket socket = f.rawSocket();
        sendMessage(socket, Message::make(dbMsg, std::string(4, '\0')));
        CHECK(!recvMessage(socket).has_value());
    }
    // The server keeps serving other clients.
    CHECK_EQ(f.connect()->runCommandChecked("admin", fromjson("{ping: 1}"))["ok"].numberInt(), 1);
}

void testShutdown() {
    auto f = std::make_unique<Fixture>();
    auto client = f->connect();
    CHECK_EQ(f->server.numOpenSessions(), 1);
    CHECK_EQ(client->runCommand(OpMsgRequest::fromDBAndBody("test", fromjson("{shutdown: 1}")))["codeName"].str(),
             std::string("Unauthorized"));
    CHECK(!f->service.isShutdownRequested());
    client->runCommandChecked("admin", fromjson("{shutdown: 1}"));
    CHECK(f->service.isShutdownRequested());

    const int port = f->server.port();
    f->server.shutdown();
    CHECK_THROWS(client->runCommandChecked("admin", fromjson("{ping: 1}")), DBException);
    f.reset();
    CHECK_THROWS_CODE(DBClientConnection::connect("127.0.0.1", port, "test"), ErrorCodes::HostUnreachable);
}

} // namespace

int main() {
    testHandshakeAndCommands();
    testShellOverNetwork();
    testConcurrentClients();
    testMoreToCome();
    testChecksummedRequest();
    testBadMessagesCloseTheConnection();
    testShutdown();
    return testing::report("network");
}
