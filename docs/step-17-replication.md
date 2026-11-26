# Step 17：复制

## 目标

```
$ mongod --port 27991 --dbpath /data/rs1 --replSet rs0
replica set rs0: PRIMARY
$ mongod --port 27992 --dbpath /data/rs2 --replSet rs0 --syncFrom 127.0.0.1:27991
replica set rs0: SECONDARY, syncing from 127.0.0.1:27991

$ mongo --port 27991 --eval "db.users.insertMany([{_id: 1, name: 'Alice'}, {_id: 2, name: 'Bob'}])" \
                     --eval "db.users.updateOne({_id: 2}, {\$set: {age: 30}})" --eval "db.users.createIndex({name: 1})"
$ mongo --port 27992 --eval "db.users.find()" --eval "db.users.insertOne({_id: 3})"
{ _id: 1, name: "Alice" }
{ _id: 2, name: "Bob", age: 30 }
MongoServerError[NotWritablePrimary]: not primary

$ mongo --port 27991 --eval "use local" --eval "db.oplog.rs.find()"
{ _id: Timestamp(1795723318, 1), ts: Timestamp(1795723318, 1), op: "c", ns: "test.$cmd", o: { create: "users" }, wall: ... }
{ _id: Timestamp(1795723318, 2), ts: ..., op: "i", ns: "test.users", o: { _id: 1, name: "Alice" }, ... }
{ _id: Timestamp(1795723318, 4), ts: ..., op: "u", ns: "test.users", o2: { _id: 2 }, o: { _id: 2, name: "Bob", age: 30 }, ... }
{ _id: Timestamp(1795723318, 5), ts: ..., op: "c", ns: "test.$cmd", o: { createIndexes: "users", spec: {...} }, ... }
```

本步实现 MongoDB 复制的核心机制：

- 主节点的每个写操作在**同一个 unit of work** 里生成一条 oplog 记录；
- 从节点拉取 oplog，按顺序**幂等地**重放；
- 从节点把重放过的记录写进**自己的 oplog**，所以重启后能接着上次的位置继续，也可以被别的节点当作同步源。

为了聚焦在这些机制上，本步不实现选举：谁是主节点、谁是从节点，由启动参数决定。

## MongoDB 是怎么做的

| MongoDB | mini-mongo | 简化 |
|---------|-----------|------|
| `repl/oplog.cpp`（`logOp`、`LocalOplogInfo`、oplog slot） | `repl/oplog.{h,cpp}` 的 `LocalOplog` | 一把 slot mutex 串行化所有写 oplog 的事务 |
| `op_observer/op_observer_impl.cpp`（`onInserts`、`onUpdate`、`onDelete`、`onCreateCollection`……） | `repl::OpObserver`（静态函数） | update 记录完整的新文档，而不是 `$v: 2` diff |
| `repl/oplog_entry.idl`（`ts`、`t`、`op`、`ns`、`o`、`o2`、`wall`） | 同名字段，另加 `_id: ts` | 没有 term `t`、`ui`（UUID）、`lsid` / `txnNumber` |
| `repl/oplog.cpp` 的 `applyOperation_inlock`、`applyCommand_inlock` | `repl::applyOplogEntry` | 单线程按顺序应用；MongoDB 按文档 `_id` 哈希分到多个 writer 线程并行应用 |
| `repl/bgsync.cpp`、`oplog_fetcher.cpp`（tailable awaitData 游标）、`oplog_applier_impl.cpp` | `repl/background_sync.{h,cpp}` | 用普通 find/getMore 轮询 |
| `repl/replication_coordinator_impl.cpp`（选举、心跳、写关注、读关注） | `repl/replication_coordinator.{h,cpp}` | 角色固定：`--replSet` 为主，加 `--syncFrom` 为从 |
| WiredTiger 的 oplog 可见性（all_durable timestamp） | `LocalOplog::visibleTimestamp()` | — |
| 初始同步（clone + oplog）、capped oplog、rollback | 无 | oplog 不截断，新从节点从头重放 |
| `NotWritablePrimary (10107)` | 同 | 从节点允许读（相当于总是 secondaryOk） |

## 设计

### 1. oplog 记录

| op | 含义 | o | o2 |
|----|------|---|----|
| `i` | 插入 | 完整文档 | — |
| `u` | 更新 | **更新后的完整文档** | `{_id}` |
| `d` | 删除 | `{_id}` | — |
| `c` | 命令（DDL） | `{create: c}` / `{drop: c}` / `{createIndexes: c, spec}` / `{dropIndexes: c, index}` | — |
| `n` | no-op | — | — |

`ts` 是 BSON Timestamp `(秒, 秒内序号)`，严格递增。**oplog 记录的是结果，而不是请求**：

- 一个 `updateMany({}, {$inc: {visits: 1}})` 会生成每个文档各一条 `u`，其中是加完之后的值。
- 一次 upsert 生成的是 `i`。
- `dropDatabase` 生成每个集合各一条 `drop`。

这样从节点不需要重新执行查询、匹配和 `$inc`，也就不会因为两边状态的细微差别而算出不同的结果。

MongoDB 的 oplog 没有 `_id`。WiredTiger 把 `ts` 当作 oplog 表的 RecordId，读者可以直接定位到"ts 之后"。mini-mongo 让 `_id = ts`，借助 `_id` 索引达到同样的效果：从节点查 `{_id: {$gt: 最后应用的 ts}}`，计划是 IXSCAN 直接定位。

### 2. 在同一个 unit of work 里写 oplog

```
Collection::insertDocument(doc)
    记录写入 RecordStore；更新索引
    OpObserver::onInsert(nss, doc)
        若是主节点、该写操作需要复制、且 db 不是 local:
            LocalOplog::append({op: "i", ns, o: doc})   ← 同一个 WriteUnitOfWork
```

因为和数据修改在同一个 unit of work 里：

- 事务回滚时 oplog 记录一起消失；
- Step 16 的 journal 把它们写进同一条日志记录，崩溃后要么都在、要么都不在。

"写了数据却没有 oplog"或者反过来的情况都不可能出现。这正是 MongoDB 把 oplog 设计成一个普通集合（`local.oplog.rs`）的原因。

钩子放在 `Collection` 和 catalog 层（`createCollection`、`dropCollection`、`IndexCatalog::createIndex/dropIndex`），而不是命令层，所以无论写来自 insert 命令、upsert、findAndModify 还是内部操作，都不会漏。`_id` 索引不单独记录，因为建集合时会自动建它。

### 3. oplog slot：顺序与可见性

两个线程分别写 test.a 和 test.b，它们的集合锁互不冲突，会并行执行。如果只是各自取一个时间戳就插入，可能出现：

```
线程 A: 取得 ts=5，尚未提交
线程 B: 取得 ts=6，已提交
从节点: 读到 6，记下"已应用到 6"，下次从 6 之后读      → 永远错过了 5（oplog hole）
线程 A: 回滚                                         → 若从节点读到过 5，就应用了一个不存在的写
```

mini-mongo 的做法：

- **slot**：一个写操作在第一次写 oplog 时拿到 slot mutex，一直持有到 unit of work 提交或回滚。所以分配时间戳、插入、写 journal、提交是串行的，时间戳顺序就是提交顺序。
- **可见性时间戳**：在提交的回调里把 `visible_` 推进到最新的 ts。读 oplog 的 find/getMore **先**读出 `visible_`，再扫描，遇到 `ts > visible` 就结束这一批，并关闭游标；读者下次再从断点查询。
  - 必须先读 `visible_` 再扫描。如果先扫描后读，扫到的某条记录可能随后回滚，而之后别的写又把 `visible_` 推过了它的 ts。

MongoDB 的做法更细：写者先**预留** oplog slot，各自并行提交；存储引擎维护 "all durable" 时间戳（早于它的事务都已提交），oplog 读者只能读到它为止。原理相同，只是没有把所有写者串成一队。

oplog 的写入**不加集合锁**：写者手里已经有自己集合的锁，再去锁 `{Database: local}` 会违反 Step 15 的层次规则。为此 Step 16 给 Ephemeral RecordStore 加了内部 mutex，本步给 SortedDataInterface 也加上，oplog 这张表因此可以安全地并发读写。这对应 MongoDB 中"oplog 依赖 WiredTiger 文档级并发、写 oplog 时不走普通集合锁"的特殊处理。

### 4. 幂等应用

```cpp
Status applyOplogEntry(opCtx, entry):
    UnreplicatedWritesBlock   // 这些写不再生成新的 oplog 记录
    i / u → 按 _id 做 replace + upsert          // 不存在就插入，存在就整体替换
    d     → 按 _id 删除（不存在则什么也不做）
    c     → create 已存在、drop 不存在、索引已存在 / 不存在，都视为成功
    然后把原始记录写进本地 oplog（独立的 unit of work）
```

为什么必须幂等？应用和记录进度不在同一个事务里。如果在"已应用"和"已写入本地 oplog"之间崩溃，重启后会从更早的位置再应用一遍。只要每条记录"再做一次"结果不变，重放任意一段后缀都会到达同一个状态。`testApplyIsIdempotent` 会把全部记录应用两遍，再分别从中间和最后一条重放，每次数据都与主节点一致。

这也是 oplog 记录"结果"而不是"请求"的另一个原因：`{$inc: {n: 1}}` 应用两次会多加 1，`{o: 加完之后的完整文档}` 应用多少次都一样。MongoDB 记录的 `$v: 2` diff（`{u: {n: 5}}` 这样的"设置成什么"）同样是幂等的。

### 5. 从节点

```
BackgroundSync::syncOnce(source):
    last = 本地 oplog 最后一条的 ts
    find local.oplog.rs {_id: {$gt: last}} sort {_id: 1}，batchSize 500，加 getMore
    逐条 applyOplogEntry
```

后台线程循环调用它：没有新数据就等 100ms，出错（如主节点不在）就断开、1 秒后重连。

- **进度就是本地 oplog**：不需要另外保存"应用到哪里了"。重启后读本地 oplog 的最后一条 ts 就能接着同步（`testSecondaryResumesAfterRestart`）。
- **从节点拒绝写**：
  - 写命令和 DDL 在命令层调用 `checkCanWrite`，从节点上返回 `NotWritablePrimary (10107)`。
  - `local` 库例外，因为每个节点都有自己的 local。
  - 任何节点都拒绝客户端直接写 `local.oplog.rs`。
- 从节点的 `hello` 返回 `isWritablePrimary: false, secondary: true, setName`，驱动据此把写操作发往主节点。
- `replSetGetStatus`（admin）显示 `myState`（1 主 / 2 从）、`syncSourceHost` 和 `appliedOpTime`。

### 6. 没有实现的部分

- **选举**：MongoDB 的 replica set 用类 Raft 协议（term、投票、心跳），主节点宕机后从节点自动选出新主。由此带来 rollback：旧主上没来得及复制的写要回滚。
- **写关注 `w: "majority"`**：写操作等多数节点应用后才确认，才能在故障切换中不丢数据。
- **初始同步**：新节点先克隆全部数据，再从克隆开始时的 oplog 位置追。mini-mongo 的 oplog 永不截断，新节点从头重放即可；但这要求主节点从第一次写起就开启了 `--replSet`。
- **capped oplog**：MongoDB 的 oplog 大小固定，旧记录会被覆盖。从节点落后太多时会 "too stale"，只能重新做初始同步。

## 文件清单

| 文件 | 内容 |
|------|------|
| `db/repl/oplog.{h,cpp}` | `oplogNss`、`LocalOplog`（slot、时间戳、可见性）、`OpObserver`、`applyOplogEntry`、`UnreplicatedWritesBlock` |
| `db/repl/replication_coordinator.{h,cpp}` | 角色、写检查、hello 字段、`replSetGetStatus` |
| `db/repl/background_sync.{h,cpp}` | 从节点拉取与应用 |
| `db/catalog/collection.cpp`、`create_collection.cpp`、`index_catalog.cpp` | 调用 OpObserver |
| `db/operation_context.h` | `writesAreReplicated` |
| `db/query/find.cpp` | 读 oplog 时的可见性截断 |
| `db/commands.cpp`、`commands/*.cpp` | `checkCanWrite`、hello、`replSetGetStatus` |
| `db/storage/ephemeral/ephemeral_sorted_data_interface.*`、`durable/durable_kv_engine.cpp` | 索引表内部加锁 |
| `db/service_context.h` | `ReplicationCoordinator` |
| `db/mongod_main.cpp` | `--replSet`、`--syncFrom` |
| `base/error_codes.h` | `NoReplicationEnabled (76)`、`NotWritablePrimary (10107)` |
| `tests/test_replication.cpp` | 新测试 |

## 验证

```bash
cmake --build build -j 8
ctest --test-dir build           # 49 个测试全部通过
```

`test_replication` 覆盖：

- 各种写操作生成的 oplog 记录：类型、ns、o/o2、ts 递增；local 库和失败的写不记录；
- standalone 没有 oplog，`replSetGetStatus` 返回 NoReplicationEnabled；
- 未提交的 oplog 记录对读者不可见，回滚后也从未出现；
- 从节点追上主节点：数据、索引、被删的集合和库、相同的 oplog；增量同步；
- 幂等：全部应用两遍，再从中间、从最后一条重放；
- 从节点拒绝写，local 库可写；任何节点都拒绝写 oplog；hello / replSetGetStatus；
- 4 个写线程并发写入的同时不断同步，最终两边一致，oplog 时间戳严格递增；
- 从节点（持久化引擎）重启后接着上次的位置同步，只拉取新的 10 条；
- 后台线程模式。

连续运行 10 次，没有失败。还用两个真实的 mongod 进程验证过（见"目标"中的输出）。

## 思考题

1. 为什么 oplog 要和数据写在同一个 unit of work 里？如果在提交后再写 oplog，崩溃会造成什么不一致？
2. `updateMany` 改了 1000 个文档，oplog 里有几条记录？为什么不直接记录这条 update 命令？
3. 一条 `{op: "u", o: {$inc: {n: 1}}}` 形式的记录为什么不幂等？MongoDB 的 `$v: 2` diff 是怎样做到幂等的？
4. 不用 slot mutex，只让每个写者自己取时间戳并提交，从节点会怎样漏掉记录？MongoDB 是怎样在允许并行提交的同时避免这个问题的？
5. 读 oplog 时为什么必须先读可见性时间戳、再扫描，而不能反过来？
6. 从节点允许读，读到的数据可能比主节点旧多少？`readConcern: "majority"` 和 `w: "majority"` 分别解决什么问题？
7. 主节点宕机后，如果手动把从节点改成主节点，旧主上那些还没被拉走的写会怎样？这就是 MongoDB 需要 rollback 的原因。

## 下一步

学习计划中的 17 步到这里全部完成。可以继续深入的方向：

- **选举与 rollback**：term、投票、心跳，主节点故障自动切换；
- **写关注与读关注**：`w: "majority"`、`readConcern: "majority"`、因果一致性；
- **初始同步与 capped oplog**；
- **多文档事务**：会话（lsid / txnNumber）、快照隔离；
- **分片**：chunk、mongos 路由、balancer。
