# Step 16：持久化

## 目标

```
$ mkdir -p /tmp/db && mongod --port 27996 --dbpath /tmp/db
storage engine: durable, dbpath /tmp/db
recovery: no checkpoint, replayed 0 journal entries
$ mongo --port 27996 --eval "db.users.insertMany([{_id: 1, name: 'Alice'}, {_id: 2, name: 'Bob'}])" \
                     --eval "db.users.createIndex({name: 1})"
$ taskkill /F /IM mongod.exe          ← 模拟崩溃：没有任何清理

$ mongod --port 27996 --dbpath /tmp/db
recovery: loaded checkpoint at lsn 0, replayed 4 journal entries
$ mongo --port 27996 --eval "db.users.find()" --eval "db.users.getIndexes()"
{ _id: 1, name: "Alice" }
{ _id: 2, name: "Bob" }
[ { v: 2, key: { _id: 1 }, name: "_id_" }, { v: 2, key: { name: 1 }, name: "name_1" } ]
```

本步回答一个问题：**一个写操作被确认之后，怎样保证进程崩溃、甚至断电，它都不会丢？** 做法与 WiredTiger 一致：

- 预写日志（journal / WAL）；
- 定期 checkpoint；
- 启动时恢复：最近的 checkpoint 加上它之后的日志；
- 持久化的目录（`_mdb_catalog`），重启后重新把表认出来。

## MongoDB 是怎么做的

| MongoDB / WiredTiger | mini-mongo | 简化 |
|---------|-----------|------|
| WiredTiger 的 cache（B 树页在内存，按需读写磁盘） | 表全部在内存（沿用 ephemeral 的 map） | 数据必须能全部装进内存；没有页、没有淘汰 |
| WiredTiger log（`journal/WiredTigerLog.*`），记录事务的 redo | `db/storage/durable/journal.{h,cpp}` | 一个文件；物理 redo 记录用 BSON 编码 |
| `storage.journal.commitIntervalMs` = 100，JournalFlusher 线程 | `--journalCommitInterval`、`StorageBackgroundTasks` | 没有 `j: true` 写关注 |
| checkpoint，默认每 60 秒（`--syncdelay`），Checkpointer 线程 | `DurableKVEngine::checkpoint()` 写 `checkpoint.bson` | 每次写出全部数据，不是增量的 |
| 恢复：最近一次 checkpoint + 重放其后的日志 | 构造 `DurableKVEngine` 时完成 | — |
| `_mdb_catalog` 与 `StorageEngineImpl::loadCatalog` | `db/storage/durable_catalog.{h,cpp}`、`ServiceContext` 构造函数 | multikey 不持久化，启动时重新计算 |
| `mongod.lock` 防止两个进程共用 dbpath | 无 | — |
| `fsync` 命令 | `fsync` 命令（admin） | 不支持 `lock: true` |

## 设计

### 1. 分层：引擎只懂表，目录只是一张表

```
ServiceContext 构造
   │  ① DurableKVEngine(dbpath)：读 checkpoint，重放 journal → 所有表回到崩溃前已提交的状态
   │  ② 打开 _mdb_catalog 表，逐条读出 {ns, ident, indexes:[{spec, ident}]}
   │  ③ 为每条建立 Collection 和 IndexCatalog 条目，指向已经恢复好的表
   ▼
CollectionCatalog（内存）
```

存储引擎完全不知道"集合"和"索引"，它只知道 ident（`collection-3`、`index-4`），也就是前面存储层设计的那层抽象。`_mdb_catalog` 本身就是引擎里一张普通的表：建集合时向它插入一条记录、建索引时更新这条记录。**这些写入和 DDL 本身在同一个 unit of work 里**，所以它们一起进 journal、一起被恢复，不会出现"表建好了，目录里却没有"的情况。

### 2. Journal：只有 redo 的预写日志

每个 unit of work 提交时，它做过的所有物理修改作为**一条** journal 记录追加到文件末尾：

```
uint32 length    后面的字节数
uint32 crc32c    后面这些字节的校验和
int64  lsn       日志序号，每条 +1
BSON   op...     {op: "put", ident: "collection-3", id: 7, data: BinData}
                 {op: "delete", ident, id}   {op: "truncate", ident}
                 {op: "index", ident, ks: BinData, key: {...}}   {op: "unindex", ident, ks}
                 {op: "createRecordStore", ident}  {op: "createIndex", ident, ordering, unique}  {op: "drop", ident}
```

实现方式：`DurableRecordStore` / `DurableSortedDataInterface` 继承自 ephemeral 版本，每个写方法先调用父类方法修改内存，再把对应的 op 交给本操作的 `DurableRecoveryUnit` 暂存。`RecoveryUnit` 新增了两个钩子：

- `doCommitUnitOfWork()`：把暂存的 op 作为一条记录写入 journal；
- `doAbortUnitOfWork()`：丢弃暂存的 op。

**为什么只有 redo、没有 undo？** 被回滚的 unit of work 从来不会进入 journal，日志里只有已提交的修改，恢复时只需要按顺序重做。WiredTiger 也是这样：未提交的事务不写日志。相比之下，传统的 ARIES 式数据库会把未提交的修改刷盘，所以既需要 redo 也需要 undo。

**op 是"物理"且"幂等"的**：记录的是"第 7 条记录现在是这些字节"，而不是"给 count 加 1"。重做两次和重做一次的结果相同，这让恢复简单而且稳健。

**并发**：多个线程同时提交时，追加由 journal 的 mutex 串行化。同一张表的写入本来就被集合 X 锁串行化了，而且提交（也就是写 journal）发生在持锁期间，所以 journal 中同一张表的修改顺序和内存中的一致。

### 3. 持久性的两个层次：write 与 fsync

| 事件 | 会丢失什么 |
|------|---------|
| mongod 进程崩溃 / 被 kill | 什么都不丢：`append` 返回前已经 `fwrite` + `fflush` 到了操作系统 |
| 操作系统崩溃 / 断电 | 最后一次 `fsync` 之后的写入，最多 `--journalCommitInterval`（默认 100ms） |

每次提交都 fsync 太慢（一次几毫秒），所以后台线程每 100ms fsync 一次，一次就覆盖期间的所有提交，这叫 **group commit**。MongoDB 的默认行为相同；客户端用写关注 `{j: true}` 可以要求"等 fsync 之后再确认"（mini-mongo 没有实现）。

Windows 上的 fsync 是 `_commit(fd)`，POSIX 上是 `fsync(fd)`，都封装在 `FileIO::sync` 里。

### 4. 撕裂写（torn write）

断电可能恰好发生在写一条记录的中途，留下半条记录。恢复时逐条读取：

- 长度字段超出文件剩余部分；
- 或者 CRC 不对；
- 或者 BSON 不合法；

遇到这几种情况就**停止**，把这一位置之后的所有内容视为损坏的尾部并丢弃。这是安全的，因为这些记录对应的写入从来没有被确认为持久，不可能是"已确认"的写入。中间某条记录损坏时，后面的记录也全部丢弃，因为在它们之前的修改丢失了，后面的重做结果就不可信。

### 5. Checkpoint

```
checkpoint():                                  调用者持有全局 S 锁：没有任何写操作在进行
    out = {format, version, lsn: 当前最后一条 journal 的 LSN, numTables}
          每张表：{table, kind, nextId/ordering/unique, numRecords}，然后每条记录/索引项一个文档
          {end: true, crc: 前面所有字节的 crc32c}
    写入 checkpoint.bson.tmp → fsync → 原子重命名为 checkpoint.bson
    清空 journal
```

- **原子替换**：先写临时文件、fsync，再 `rename` 覆盖旧文件（Windows 上用 `MoveFileEx(MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)`）。任何时刻磁盘上要么是完整的旧 checkpoint，要么是完整的新 checkpoint。
- **LSN 的作用**：如果崩溃恰好发生在"新 checkpoint 已写好"和"journal 已清空"之间，journal 里的记录其实已经包含在 checkpoint 中。恢复时跳过所有 `lsn <= checkpoint.lsn` 的记录（`entriesSkipped`）。
- **一致性**：`ServiceContext::checkpoint()` 先拿全局 S 锁。S 与所有写操作的全局 IX 冲突，所以拿到锁时没有写操作在进行，写出的是一个一致的快照。代价是 checkpoint 期间写操作要等待。WiredTiger 用 MVCC 快照做 checkpoint，不会阻塞写操作。
- **全量写**：mini-mongo 每次写出所有数据。WiredTiger 只写出变化过的 B 树页，旧页通过 copy-on-write 保留到 checkpoint 完成。

### 6. 启动恢复

```
DurableKVEngine(dbpath):
    dbpath 不存在 → NonExistentPath (29)
    如果有 checkpoint.bson：加载所有表，checkpointLsn = header.lsn（校验末尾的 crc）
    读 journal：lsn <= checkpointLsn 的跳过，其余逐个 op 重做
    丢弃撕裂的尾部
    立即做一次 checkpoint，journal 清空
```

最后这次 checkpoint 很重要：如果不做，新的 journal 记录会追加在那段撕裂的尾部之后，下次恢复读到撕裂处就停了，后面的新记录全部丢失。

然后 `ServiceContext` 读 `_mdb_catalog` 重建 CollectionCatalog，并把 ident 计数器设为现有 ident 中最大的编号加一，保证新建的表不会和旧表重名。索引的 multikey 状态没有持久化，启动时扫描一遍文档重新算出来（`IndexCatalog::addExistingIndex`）。MongoDB 会把 multikey 写进 `_mdb_catalog`。

### 7. mongod

```
mongod --dbpath data/db              默认引擎 durable；目录必须已经存在（与 MongoDB 一致）
       --storageEngine ephemeral     内存引擎，退出即丢
       --syncdelay 60                checkpoint 间隔（秒）
       --journalCommitInterval 100   journal fsync 间隔（毫秒）
```

- 正常退出（`shutdown` 命令或 Ctrl+C）时：停止接收连接 → 停止后台线程 → 做最后一次 checkpoint。所以下次启动 `replayed 0 journal entries`。
- 被强杀时：下次启动从 checkpoint 加 journal 恢复。
- `db.adminCommand({fsync: 1})`：立即 fsync 并做 checkpoint。

### 8. 顺带的修改

- `EphemeralRecordStore` 加了内部 mutex：`_mdb_catalog` 被所有数据库共享，建 test.a（持有 test X）和建 other.b（持有 other X）的两个线程会同时写这张表，而集合锁保护不了它。
- `EphemeralKVEngine` 的表工厂改为虚函数，`DurableKVEngine` 通过继承复用它的 map、mutex 和回滚逻辑，只覆盖"写日志"的部分。
- `Ordering` 增加 `bits()` / `fromBits()`，以便把索引的方向写到磁盘上。

## 文件清单

| 文件 | 内容 |
|------|------|
| `db/storage/durable/journal.{h,cpp}` | 记录格式、追加、sync、truncate、读取并检测撕裂 |
| `db/storage/durable/durable_kv_engine.{h,cpp}` | `DurableRecoveryUnit`、`DurableRecordStore`、`DurableSortedDataInterface`、checkpoint、恢复 |
| `db/storage/durable/file_io.{h,cpp}` | fsync、原子重命名、原子写文件、致命错误 |
| `db/storage/durable_catalog.{h,cpp}` | `_mdb_catalog` |
| `db/storage/storage_background_tasks.{h,cpp}` | journal 刷盘与定期 checkpoint 线程 |
| `db/service_context.{h,cpp}` | 启动时 loadCatalog、`checkpoint()` |
| `db/catalog/create_collection.cpp`、`index_catalog.{h,cpp}` | DDL 写 `_mdb_catalog`；`addExistingIndex` |
| `db/storage/recovery_unit.{h,cpp}` | `doCommitUnitOfWork` / `doAbortUnitOfWork` 钩子 |
| `db/storage/ephemeral/*`、`kv/kv_engine.h` | 可继承、内部 mutex、`name/isDurable/flushJournal/checkpoint` |
| `db/mongod_main.cpp` | 新选项、恢复日志、退出前 checkpoint |
| `db/commands/generic_commands.cpp` | `fsync` 命令 |
| `base/error_codes.h` | `NonExistentPath (29)` |
| `tests/test_journal.cpp`、`tests/test_persistence.cpp` | 新测试 |

## 验证

```bash
cmake --build build -j 8
ctest --test-dir build           # 48 个测试全部通过
```

- `test_journal`：
  - 往返读写；
  - 截掉最后 3 字节（撕裂）只丢最后一条；
  - 翻转中间记录的一个比特，从那里起全部丢弃；
  - truncate 之后 LSN 继续递增。
- `test_persistence`：
  - 引擎级（析构引擎而不做 checkpoint，就等于崩溃）：
    - 已提交的写入恢复，未提交的不出现，RecordId 继续递增；
    - checkpoint 后 journal 为空，恢复只重放 checkpoint 之后的记录；
    - checkpoint 写好但 journal 没清空，旧记录被按 LSN 跳过；
    - 撕裂的尾部被丢弃，恢复后 journal 为空；
    - 索引表的方向、唯一性、增删项，以及 drop，在重启后都正确；
    - dbpath 不存在。
  - 服务器级：
    - 插入、建唯一索引和 multikey 索引、建了又删的集合、`$push` 更新，重启后全部正确；
    - 唯一约束仍然生效；
    - multikey 被重新识别；
    - 新集合的 ident 不和旧的冲突；
    - 4 个线程并发写入，中间夹一次 checkpoint，崩溃后数量正确；
    - `fsync` 之后恢复不需要重放任何记录。
- 端到端：真实的 mongod 被 `taskkill /F` 之后重启，数据和索引都在；正常 shutdown 后重启 `replayed 0 journal entries`。

`test_persistence` 和 `test_concurrency` 各连续运行 8 次，都没有失败。

## 思考题

1. 为什么 mini-mongo 的 journal 只需要 redo、不需要 undo？如果引擎允许把未提交的修改写进数据文件，恢复要多做什么？
2. 物理日志（"第 7 条记录是这些字节"）和逻辑日志（"insert {...}"）各有什么优缺点？MongoDB 的 oplog 是哪一种？为什么复制要用它？
3. checkpoint 和"清空 journal"之间崩溃时，LSN 跳过了已经在 checkpoint 里的记录。如果去掉 LSN，因为 op 是幂等的，结果还会对吗？试着构造一个反例：truncate 后又插入。
4. group commit 下，确认给客户端的写入在断电时可能丢失。MongoDB 的 `{w: 1, j: true}` 是怎么解决的？代价是什么？
5. 恢复的最后为什么一定要先做一次 checkpoint（或者至少截掉撕裂的尾部），然后才能接受新的写入？
6. checkpoint 时持有全局 S 锁，期间所有写操作都被阻塞。WiredTiger 是怎样在不阻塞写入的前提下得到一致快照的？

## 下一步

Step 17：复制。

- 每个写操作在同一个 unit of work 里生成一条**逻辑**的 oplog 记录（`local.oplog.rs`），格式为 `{ts, op: "i"/"u"/"d", ns, o}`；
- oplog 的 apply 要做到幂等；
- 实现一个简化的主从复制：从节点不断拉取主节点的 oplog 并应用。
