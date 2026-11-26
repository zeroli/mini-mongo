# Step 14：网络与 Wire Protocol

## 目标

```
$ mongod --port 27999
db version v0.14.0 (mini-mongo step 14)
storage engine: ephemeral (data is lost on exit)
Waiting for connections on 127.0.0.1:27999
connection accepted from 127.0.0.1:52659 #1 (1 connection now open)
end connection #1 (0 connections now open)
...

$ mongo --port 27999 --eval "db.c.insertMany([{_id: 1}, {_id: 2}])"
{ acknowledged: true, insertedIds: { 0: 1, 1: 2 } }
$ mongo --port 27999 --eval "db.c.find()" --eval "db.adminCommand('shutdown')"
{ _id: 1 }
{ _id: 2 }                       ← 数据在服务器里，跨 shell 进程存在
{ ok: 1 }
$ mongo --port 27998
MongoNetworkError: Error connecting to 127.0.0.1:27998 :: caused by :: Connection refused
```

服务器和 shell 终于是两个进程了。本步实现：

- MongoDB 线上协议的消息头和 **OP_MSG** 编解码，包括 document sequence、`moreToCome`、CRC-32C 校验和；
- 跨平台的 TCP Socket（Windows 上的 Winsock、其他平台上的 BSD socket）；
- **每连接一个线程**的 `TransportServer`；
- 用一把**全局锁**保证多个连接同时访问时的正确性；
- 客户端 `DBClientConnection` 与 `hello` 握手；
- `mongod --port/--bind_ip`、`shutdown` 命令、Ctrl+C 退出；`mongo --host/--port`，以及保留的 `--inproc` 模式。

## MongoDB 是怎么做的

| MongoDB | mini-mongo | 简化 |
|---------|-----------|------|
| `rpc/message.h`（`MsgHeader`、`Message`、`NetworkOp`） | `rpc/message.{h,cpp}` | 消息存在 `std::string` 里 |
| `rpc/op_msg.cpp`（`OpMsg::parse`、`OpMsgBuilder`、`appendChecksum`） | `rpc/op_msg.cpp` 中的 `op_msg::parse` / `serialize` / `refreshChecksum` | 不支持 exhaust |
| `util/net/`、`transport/asio/`（基于 ASIO 的异步网络） | `util/net/socket.{h,cpp}`（阻塞 socket） | 只支持 IPv4，没有 TLS |
| `transport/service_executor_synchronous.cpp`、`session_workflow.cpp` | `transport/transport_server.{h,cpp}` | 每连接一线程，没有线程池 |
| `transport/message_compressor_*`（snappy、zstd、zlib） | 无 | 不支持压缩 |
| `client/dbclient_connection.cpp`、`client/mongo_uri.cpp` | `client/dbclient_connection.{h,cpp}` | 没有 URI 解析、认证、连接池 |
| 全局锁（MongoDB 2.0 之前） | `ServiceContext::getGlobalMutex()` | Step 15 换成 LockManager |
| `util/crc32c.cpp`（SSE4.2 / ARMv8 指令） | `util/crc32c.cpp`（查表法） | — |

## 设计

### 1. 消息头

每条消息都以 16 字节的消息头开始，所有整数都是小端：

```
int32 messageLength   整条消息的长度（含消息头）
int32 requestID       发送方自选的编号
int32 responseTo      回复所对应的 requestID（请求中为 0）
int32 opCode          2013 = OP_MSG
```

从 TCP 读取一条消息分两步：先读 16 字节，取出长度，检查它在 `[16, 48MB]` 之内（防止对端用一个巨大的长度耗尽内存），再读剩下的字节（`transport/message_io.cpp`）。TCP 是字节流，一次 `recv` 可能只拿到半条消息，所以 `Socket::recvAll` 必须循环读取，直到凑够为止。

MongoDB 6.0 起只接受 OP_MSG；以前的 OP_QUERY（2004）等旧操作码会被拒绝。mini-mongo 收到它们时直接关闭连接。

### 2. OP_MSG

```
uint32 flagBits
section*:
    kind 0: <BSON 文档>                              body，有且只有一个
    kind 1: int32 size, cstring 标识符, <BSON 文档>*  document sequence
[uint32 CRC-32C]                                      flagBits 中有 checksumPresent 时才有
```

`flagBits` 的约定：

| 位 | 含义 |
|----|------|
| 0 `checksumPresent` | 消息末尾带校验和 |
| 1 `moreToCome` | 发送方不需要回复（fire-and-forget），服务器什么也不回 |
| 16 `exhaustAllowed` | 客户端允许服务器连续推送多个回复（未实现，忽略） |

**低 16 位是"必须理解"的位，高 16 位是"可选"的位。** 接收方遇到不认识的低位必须报错（`50695`），遇到不认识的高位可以忽略。这样协议可以向前演进：新加的可选特性不会让旧服务器出错，而必须理解的特性会被明确拒绝，不会被悄悄误解。

解析时逐一校验（`op_msg::parse`）：

| 情况 | 错误码 |
|------|--------|
| 没有 body | 40587 |
| 多个 body | 40430 |
| document sequence 标识符重复 | 40431 |
| 未知的 section kind | 40432 |
| 文档长度越界 | ProtocolError |
| 文档内容不是合法 BSON | InvalidBSON（用 Step 2 的 `validateBSON`） |
| 校验和不符 | 51252 |

服务器收到的是不可信的字节，所以**所有长度在使用前都要先检查边界**。

**校验和覆盖了消息头。** 因此要先设置 `requestID`/`responseTo`，再计算校验和（MongoDB 的 `OpMsg::appendChecksum` 就是在发送前才计算）。测试一开始就踩了这个坑：先 `serialize` 再 `setRequestId`，服务器报 `Invalid checksum`。为此提供了 `op_msg::refreshChecksum()`。

CRC-32C（Castagnoli 多项式）用查表法实现，一次处理一个字节。标准校验值 `crc32c("123456789") = 0xE3069283`。MongoDB 会使用 CPU 的 CRC32 指令来加速。

### 3. Socket：隔离平台差异

`util/net/socket.h` 不包含任何平台头文件，句柄存成 `std::intptr_t`。Windows 上的 `SOCKET` 是 `UINT_PTR`，`INVALID_SOCKET` 转换后恰好是 -1，与 POSIX 一致。差异都集中在 `.cpp` 里：

| | Windows | POSIX |
|---|---------|-------|
| 初始化 | `WSAStartup`（`initNetworking()`，只执行一次） | 无 |
| 关闭 | `closesocket` | `close` |
| 错误码 | `WSAGetLastError()` | `errno` |
| 写入已关闭的连接 | 返回错误 | 默认发 SIGPIPE 杀死进程，所以 send 时加 `MSG_NOSIGNAL` |
| `SO_REUSEADDR` | 会允许两个进程抢同一个端口，所以不用 | 用它避免重启时卡在 TIME_WAIT |
| 唤醒阻塞在 `accept()` 的线程 | 必须 `closesocket` | `shutdown(SHUT_RDWR)` 即可 |

连接一律设置 `TCP_NODELAY`：请求和回复都是小消息，Nagle 算法会让它们白白等待。

### 4. TransportServer：每连接一个线程

```
accept 线程:   loop { socket = accept(); 新建 Session; 启动 session 线程 }
session 线程:  loop {
                   msg = recvMessage()            对端关闭 → 结束
                   opCode 不是 OP_MSG             → 关闭连接
                   request = op_msg::parse(msg)   格式错误 → 关闭连接
                   reply = entryPoint.handleRequest(request)
                   有 moreToCome                   → 不回复
                   send(serialize(reply)，responseTo = msg.requestID)
               }
```

- **格式错误的消息直接断开连接**，而不是回复错误：既然无法解析，就无法确定对端是谁、在说什么。
- **命令错误则正常回复** `{ok: 0}`，连接继续可用。
- **shutdown 的顺序**：先关闭监听 socket 并 join accept 线程，保证不会再有新连接；然后 `shutdown()` 每个连接的 socket，唤醒阻塞在 `recv` 的线程；最后 join 全部线程。

MongoDB 的默认传输层使用 ASIO，但"同步"服务执行器同样是每连接一个线程。一万个连接就是一万个线程，这也是 MongoDB 后来引入线程池执行器的原因。

### 5. 全局锁

以前所有请求都在一个线程里执行。现在有了多个连接线程，而 Collection、索引、CursorManager 都不是线程安全的。最简单的正确做法是让请求串行执行：

```cpp
BSONObj ServiceEntryPoint::handleRequest(const OpMsgRequest& request) {
    std::lock_guard<std::mutex> globalLock(service_->getGlobalMutex());
    ...
}
```

这正是 MongoDB 2.0 之前的做法：一把全局读写锁。测试中 4 个客户端并发插入 200 个文档，结果全部正确。代价是没有任何并行，一个慢查询会挡住所有人。Step 15 会用分层的意向锁（全局 → 数据库 → 集合）取代它，让读操作可以并行。

### 6. 客户端与握手

```cpp
auto connection = DBClientConnection::connect("127.0.0.1", 27017, "mini-mongo shell");
// connect 之后立即发送：
//   {hello: 1, client: {application: {name}, driver: {name, version}}, $db: "admin"}
```

驱动连接后发送的第一条命令总是 `hello`（旧名 `isMaster`）。回复告诉客户端：

- 服务器是不是可写的主节点；
- 文档大小上限（16MB）和消息大小上限（48MB）；
- 支持的线上协议版本范围（`minWireVersion` / `maxWireVersion`），客户端据此决定可以使用哪些特性。

`runCommand` 给每个请求一个递增的 `requestID`，并检查回复的 `responseTo` 是否与之一致。

### 7. 进程

- `mongod [--port n] [--bind_ip addr]`：默认监听 `127.0.0.1:27017`，打印连接日志。退出方式有两种：
  - `db.adminCommand('shutdown')`：`shutdown` 只能在 admin 库上运行。mini-mongo 先回复 `ok`，再退出。
  - Ctrl+C：信号处理函数里只能做"异步信号安全"的事，所以它只把一个 `std::atomic<bool>` 置位，主线程轮询这个标志。
- `mongo [--host h] [--port n]`：默认通过 TCP 连接，启动时打印 `Connecting to` 和服务器版本（来自 `buildInfo`）。
- `mongo --inproc`：保留以前的进程内模式，方便没有服务器时学习和测试。ctest 的 `shell_eval` 改用这种模式。

存储引擎仍然是内存的，所以 mongod 退出后数据就没有了。持久化在 Step 16。

## 文件清单

| 文件 | 内容 |
|------|------|
| `rpc/message.{h,cpp}` | `Message`、`NetworkOp`、消息头读写 |
| `rpc/op_msg.{h,cpp}` | `op_msg::flags/parse/serialize/refreshChecksum` |
| `util/crc32c.{h,cpp}` | CRC-32C |
| `util/net/socket.{h,cpp}` | 跨平台 TCP socket |
| `transport/message_io.{h,cpp}` | 按消息读写 |
| `transport/transport_server.{h,cpp}` | 监听、会话线程、关闭 |
| `client/dbclient_connection.{h,cpp}` | TCP 客户端、hello 握手 |
| `db/service_context.h` | 全局互斥锁、shutdown 标志 |
| `db/service_entry_point.cpp` | 加全局锁 |
| `db/commands/generic_commands.cpp` | `shutdown` 命令 |
| `db/mongod_main.cpp`、`shell/shell_main.cpp` | 进程入口 |
| `base/error_codes.h` | `HostUnreachable (6)`、`SocketException (9001)` |
| `CMakeLists.txt` | 链接 `Threads::Threads`，Windows 上链接 `ws2_32` |
| `tests/test_wire_protocol.cpp`、`tests/test_network.cpp` | 新测试 |

## 验证

```bash
cmake --build build -j 8
ctest --test-dir build                     # 44 个测试全部通过
./build/mongod --port 27999 &
./build/mongo --port 27999 --eval "db.c.insertOne({_id: 1})"
./build/mongo --port 27999 --eval "db.c.find()" --eval "db.adminCommand('shutdown')"
```

- `test_wire_protocol`：
  - CRC-32C 的标准校验值；
  - 消息头的字节布局；
  - OP_MSG 往返编解码（body、document sequence、校验和）；
  - 篡改或改号之后校验和失效，`refreshChecksum` 可以修复；
  - 必须位和可选位的处理；
  - 各种畸形消息。
- `test_network` 在进程内启动一个监听随机端口（port 0）的服务器：
  - 握手与命令；
  - 通过网络运行 shell，包括 `it` 走 getMore；
  - 4 个线程并发插入；
  - `moreToCome` 不回复；
  - 带校验和的请求；
  - 畸形消息和旧操作码会关闭连接，而服务器继续为其他客户端服务；
  - `shutdown` 需要 admin 库；
  - 服务器关闭后客户端报错，再连接得到 HostUnreachable。

  连续运行 10 次，没有失败。

尚未验证：真正的 mongosh 能否连接。mongosh 在握手之后还会发送 `getCmdLineOpts`、`getParameter`、`atlasVersion` 等命令，mini-mongo 不认识的命令会返回 `CommandNotFound`，mongosh 对其中一部分的处理是否足够宽容还需要实际测试。

## 思考题

1. 为什么必须先读消息头、检查长度，再分配缓冲区？如果直接按对端声明的长度分配内存会怎样？
2. OP_MSG 为什么把 flagBits 分成"必须理解"和"可选"两半？举一个需要"必须理解"的特性。
3. 格式错误的消息为什么要断开连接，而不是回复一个错误？
4. `moreToCome` 适合哪些场景？客户端怎样才能知道 fire-and-forget 的写入失败了？
5. 每连接一个线程有什么问题？有 1 万个空闲连接时，内存和调度会怎样？
6. 有了全局锁，4 个客户端的插入互不干扰。如果去掉它，最先出问题的可能是哪个数据结构？

## 下一步

Step 15：并发控制。实现 MongoDB 的 LockManager：全局、数据库、集合三级资源，`IS/IX/S/X` 四种锁模式与兼容矩阵，`AutoGetCollection` 这样的 RAII 锁辅助类；读操作并行，写操作按集合互斥；以及长查询在 work() 之间的让步（yield）。
