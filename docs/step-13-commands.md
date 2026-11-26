# Step 13：命令层

## 目标

到 Step 12 为止，shell 直接调用 `Helpers::insert`、`runFind`、`performUpdate` 这些 C++ 函数。真正的 MongoDB 不是这样工作的：**客户端只会发送命令文档，服务器只会返回回复文档**。

```
test> db.runCommand({insert: "c", documents: [{_id: 1}, {_id: 1}]})
{ n: 1, writeErrors: [ { index: 1, code: 11000, errmsg: "E11000 duplicate key error ..." } ], ok: 1 }
test> db.runCommand({find: "c", filter: {}, batchSize: 1})
{ cursor: { firstBatch: [ { _id: 1 } ], id: 0, ns: "test.c" }, ok: 1 }
test> db.runCommand({nope: 1})
MongoServerError[CommandNotFound]: no such command: 'nope'
test> db.adminCommand({listDatabases: 1, nameOnly: true})
{ databases: [ { name: "test" } ], ok: 1 }
```

本步建立这一层：

- `OpMsgRequest`：命令请求，包括 body 和 document sequence。
- `Command` 与 `CommandRegistry`：按名字找到命令。
- `ServiceEntryPoint`：统一的分发、错误转换、`ok` 字段。
- 约 25 个命令。
- `DBClientBase` / `DBDirectClient`：客户端接口。

shell 中的每条语句都改成"构造命令 → 发送 → 解析回复"，和 mongosh 一样。Step 14 只需要再实现一个走 TCP 的 `DBClientBase`。

## MongoDB 是怎么做的

| MongoDB | mini-mongo | 简化 |
|---------|-----------|------|
| `rpc/op_msg.h`（`OpMsgRequest`、`OpMsg::DocumentSequence`） | `rpc/op_msg.{h,cpp}` | 还不涉及线上格式（Step 14） |
| `db/commands.h`（`Command`、`BasicCommand`、`TypedCommand`、`CommandRegistry`、`MONGO_REGISTER_COMMAND`） | `db/commands.{h,cpp}` | 一个 `Command` 基类加 lambda 形式的 `FunctionCommand`；显式注册 |
| IDL 生成的请求类（`write_ops.idl`、`find_command.idl`……） | 手写解析 + `checkKnownFields` | 只校验用到的字段 |
| `db/service_entry_point_common.cpp` | `db/service_entry_point.{h,cpp}` | 没有认证、会话、事务、readConcern、writeConcern |
| `db/commands/find_cmd.cpp`、`getmore_cmd.cpp`、`killcursors_cmd.cpp`、`explain_cmd.cpp` | `db/commands/find_cmd.cpp` | — |
| `db/commands/write_commands.cpp` | `db/commands/write_commands.cpp` | 无批量插入优化、无重试写 |
| `run_aggregate.cpp`、`count_cmd.cpp`、`distinct.cpp` | `db/commands/aggregate_cmd.cpp` | aggregate 一次返回全部结果，游标 id 为 0 |
| `dbcommands.cpp`、`list_collections.cpp`、`list_databases.cpp`、`create_indexes_cmd.cpp`、`drop_indexes_cmd.cpp`、`list_indexes.cpp` | `db/commands/dbcommands.cpp`、`index_commands.cpp` | — |
| `client/dbclient_base.h`、`db/dbdirectclient.h` | `client/dbclient_base.{h,cpp}`、`db/dbdirectclient.h` | 只有 `runCommand` |

## 设计

### 1. 请求：OpMsgRequest

```cpp
struct OpMsgRequest {
    BSONObj body;                               // {insert: "c", ordered: true, $db: "test"}
    std::vector<DocumentSequence> sequences;    // {name: "documents", objs: [...]}
};
```

- **`$db`** 在 body 里，而不是在单独的字段中（OP_MSG 的约定）。缺少时报 `40571: OP_MSG requests require a $db argument`。
- **document sequence** 是 OP_MSG 的一种优化：一次插入 10 万个文档时，驱动不把它们塞进 body 的数组，而是作为单独的一段发送，服务器不必解析一个巨大的嵌套数组。命令通过 `getObjects("insert", "documents", required)` 读取，body 数组和 sequence 都支持；两者同时出现时报 `40413 Duplicate field`。

### 2. 命令与注册表

```cpp
class Command {
    virtual void run(OperationContext*, const OpMsgRequest&, BSONObjBuilder& result) = 0;
    virtual bool adminOnly() const;     // listDatabases 只能在 admin 库上运行
};
```

约定：

- `run` 只往 `result` 里追加回复字段，**不写 `ok`**；
- 出错就抛 `DBException`，不需要自己构造错误回复。

大部分命令只有一个函数，用 `registry.add(name, help, lambda, aliases)` 注册即可（例如 `hello` 的别名 `isMaster`）。

**静态库与自动注册的陷阱**：MongoDB 用 `MONGO_REGISTER_COMMAND(CmdFind)` 在静态构造函数中注册命令。如果把命令放在静态库里，而没有任何代码引用 `find_cmd.cpp` 中的符号，链接器就**不会把这个目标文件链接进来**——命令会悄无声息地消失。MongoDB 的构建系统通过把这些对象强制链接进来来避免这个问题。mini-mongo 让每个命令文件提供一个 `registerXxxCommands(registry)` 函数，由 `globalCommandRegistry()` 显式调用（见 `db/commands/command_groups.h`）。

### 3. ServiceEntryPoint：统一的回复格式

```
handleRequest(request):
    db = request.$db                      ← 缺失 40571，非法 InvalidNamespace
    command = registry.find(第一个字段)    ← 找不到 59 CommandNotFound
    adminOnly 且 db != admin              ← 13 Unauthorized
    opCtx = 新的 OperationContext
    command.run(opCtx, request, reply);  reply.ok = 1.0
任何 DBException → {ok: 0.0, errmsg, code, codeName}
```

例如 `{ ok: 0.0, errmsg: "no such command: 'frobnicate'", code: 59, codeName: "CommandNotFound" }`。没有名字的错误码，codeName 是 `Location40414` 这样的形式，与 MongoDB 相同。

### 4. 写命令：成功的命令，失败的语句

```
{insert: "c", documents: [{_id: 3}, {_id: 1}, {_id: 4}]}           ordered（默认）
→ { n: 1, writeErrors: [ { index: 1, code: 11000, errmsg: "E11000 ..." } ], ok: 1.0 }
```

写命令中的**每个文档或每条语句**独立成败：

- 命令本身仍然是 `ok: 1`，失败记录在 `writeErrors` 里，带上语句下标。
- `ordered: true` 时遇到第一个错误就停止，`ordered: false` 时继续执行后面的语句。
- 只有命令格式本身有问题（缺少 `documents`、出现未知字段）时，才返回 `ok: 0`。

`update` 回复中的 `n` 包含被 upsert 的文档数，`upserted` 列出 `{index, _id}`。`delete` 的每条语句用 `limit: 0`（全部）或 `1`（一个），其他值报错。

### 5. 查询命令与游标

| 命令 | 回复 |
|------|------|
| `{find: "c", filter, sort, projection, skip, limit, batchSize, singleBatch, hint}` | `{cursor: {firstBatch: [...], id, ns}}` |
| `{getMore: NumberLong(id), collection: "c", batchSize}` | `{cursor: {nextBatch: [...], id, ns}}` |
| `{killCursors: "c", cursors: [ids]}` | `{cursorsKilled, cursorsNotFound, cursorsAlive, cursorsUnknown}` |
| `{explain: {find: ...}, verbosity}` | `{queryPlanner, executionStats}`（`queryPlanner` 模式不含后者） |
| `{aggregate: "c", pipeline, cursor: {}}` / `explain: true` | 游标回复 / `{stages}` |
| `{count: "c", query, skip, limit}` | `{n}`，内部是 `$match → $skip → $limit → $group` |
| `{distinct: "c", key, query}` | `{values}`，数组字段贡献其元素 |

`getMore` 的 id 必须是 `NumberLong`（MongoDB 的 IDL 也如此）。`aggregate` 必须带 `cursor` 选项（explain 除外）。这些规定来自 MongoDB 的命令接口，驱动都会遵守。

### 6. 客户端：DBClientBase

```cpp
class DBClientBase {
    virtual BSONObj runCommand(const OpMsgRequest&) = 0;      // 原样返回，包括 ok: 0
    BSONObj runCommandChecked(db, command);                    // ok: 0 时抛出带原始 code 的异常
};
class DBDirectClient : public DBClientBase { ServiceEntryPoint entryPoint_; };   // 同进程
```

shell 只依赖 `DBClientBase`。

### 7. shell 的改写

| shell 语句 | 发送的命令 |
|------------|------------|
| `show dbs` | `{listDatabases: 1, nameOnly: true}`（admin 库） |
| `show collections` | `{listCollections: 1, nameOnly: true}` |
| `insertOne(doc)` | 客户端先补上 `_id: ObjectId(...)`，再发送 `{insert, documents: [doc]}` |
| `find(...).sort().limit()...` | `{find, filter, sort, limit, batchSize: 20}`；`it` → `getMore`；新的 find 先 `killCursors` 旧游标 |
| `.explain()` | `{explain: {find...}, verbosity: "executionStats"}` |
| `countDocuments(f)` | `{aggregate, pipeline: [{$match: f}, {$group: {_id: 1, n: {$sum: 1}}}], cursor: {}}` |
| `updateOne/Many/replaceOne` | `{update, updates: [{q, u, upsert, multi}]}`，用 `n - upserted` 算 matchedCount |
| `drop()` | `{drop}`，失败返回 `false` |
| `getIndexes()` | `{listIndexes}` |
| `db.runCommand(x)` / `db.adminCommand(x)` | 原样发送，`"ping"` 是 `{ping: 1}` 的简写 |

**`_id` 由客户端生成**：驱动在发送前给没有 `_id` 的文档生成 ObjectId，这样不必再查询一次就能报告 `insertedId`。服务器端的 `fixDocumentForInsert` 仍然保留，用于没有生成 `_id` 的客户端。

**写错误转成异常**：驱动看到 `writeErrors` 时会抛出异常，这里用第一个错误的 code 和 errmsg 抛出，所以 shell 的错误输出和以前一样，例如 `MongoServerError[DuplicateKey]: E11000 ...`。

mongosh 按 JavaScript 的方式显示数字，所以服务器的 `ok: 1.0` 在 shell 中显示为 `ok: 1`（见 `formatReply`）。

## 文件清单

| 文件 | 内容 |
|------|------|
| `rpc/op_msg.{h,cpp}` | `OpMsgRequest`、document sequence |
| `db/commands.{h,cpp}` | `Command`、`CommandRegistry`、`globalCommandRegistry()`、公共辅助函数 |
| `db/commands/command_groups.h` | 各命令组的注册函数 |
| `db/commands/generic_commands.cpp` | `ping` `hello`/`isMaster` `buildInfo` `listCommands` |
| `db/commands/find_cmd.cpp` | `find` `getMore` `killCursors` `explain` |
| `db/commands/write_commands.cpp` | `insert` `update` `delete` |
| `db/commands/aggregate_cmd.cpp` | `aggregate` `count` `distinct` |
| `db/commands/dbcommands.cpp` | `create` `drop` `dropDatabase` `listCollections` `listDatabases` |
| `db/commands/index_commands.cpp` | `createIndexes` `dropIndexes` `listIndexes` |
| `db/service_entry_point.{h,cpp}` | 分发与回复 |
| `client/dbclient_base.{h,cpp}`、`db/dbdirectclient.h` | 客户端 |
| `shell/shell_session.*` | 改为发送命令；新增 `runCommand` / `adminCommand` |
| `tests/test_commands.cpp` | 新测试 |

## 验证

```bash
cmake --build build -j 8
ctest --test-dir build        # 42 个测试全部通过
./build/mongo --eval "db.runCommand('ping')" --eval "db.adminCommand({listDatabases: 1})"
```

`test_commands` 直接向 `ServiceEntryPoint` 发送命令，覆盖：

- 分发与错误回复、`$db` 校验、别名、`listCommands`；
- 写命令的 ordered/unordered、writeErrors、document sequence、update 的 upserted、delete 的 limit 检查；
- find/getMore/killCursors 的游标流程，以及 explain 的两种 verbosity；
- aggregate/count/distinct；
- 集合与索引的管理命令。

原有的 shell 测试全部改走命令层，输出不变。

踩到的坑：`test_commands` 每运行几次就崩溃一次，报 `BSONElement: bad type 119`。原因是

```cpp
const BSONObj commands = f.run("{listCommands: 1}")["commands"].embeddedObject();
```

`embeddedObject()` 返回的 BSONObj 指向临时回复的缓冲区，而临时对象在这条语句结束时就被释放了。同样的问题也出现在 `for (x : explain(p)["stages"].embeddedObject())`：range-for 只延长**最外层**临时对象的生命周期。这类 bug 只在内存恰好被重用时才会出现，所以表现为偶发崩溃。

## 思考题

1. 为什么写命令在部分语句失败时仍然返回 `ok: 1`？如果改成 `ok: 0`，客户端会丢失什么信息？
2. `ordered: false` 适合什么场景？它对"已经插入了哪些文档"的推断有什么影响？
3. `_id` 由客户端生成有什么好处？如果网络超时后客户端重试插入，服务器端生成 `_id` 会出什么问题？
4. 为什么 `listDatabases` 只能在 admin 库上运行？
5. 如果命令在 `result` 里写了一半再抛异常，ServiceEntryPoint 是怎么保证回复中不会出现这一半内容的？
6. 静态库中自动注册失效的问题，除了显式调用注册函数，还有哪些解决办法（提示：`--whole-archive`、对象库）？

## 下一步

Step 14：网络与 Wire Protocol。实现 MongoDB 的消息头与 OP_MSG 编解码（flagBits、section kind 0/1、可选的 checksum），`mongod` 监听 TCP 端口、每个连接一个线程处理请求，`mongo` shell 通过一个基于 TCP 的 `DBClientBase` 连接服务器，并以 `hello` 握手开始。
