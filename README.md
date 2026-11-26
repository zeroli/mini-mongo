# mini-mongo

用 C++17 从零一步步实现一个"迷你版 MongoDB"——文档型数据库：BSON、查询匹配、执行引擎、索引、
聚合管道、命令层、Wire Protocol……目标是**学习** MongoDB 的核心架构，而不是复刻全部功能。
每一步都对照 MongoDB 源码（`c:\repo_project\mongo`）中的对应模块，保留核心思想，去掉工程化细节。

## 构建与测试

```bash
export PATH="/c/Users/zeli/tools/cmake/bin:/c/Users/zeli/tools/mingw64/bin:$PATH"
cmake -S . -B build -G "MinGW Makefiles"
cmake --build build
ctest --test-dir build --output-on-failure
./build/mongod --version
mkdir -p data/db && ./build/mongod --dbpath data/db   # 数据落盘（Step 16 起）
./build/mongo            # 连接 mongod 的交互式 shell；--inproc 则在进程内运行一个内存服务端
```

## 目录结构（模仿 MongoDB）

include 根目录是 `src/`，头文件写法与 MongoDB 一致：`#include "mongo/base/status.h"`，命名空间 `mongo`。

| 目录 | 对应 MongoDB | 内容 |
|------|-------------|------|
| `src/mongo/base/` | `src/mongo/base/` | ErrorCodes、Status、StatusWith |
| `src/mongo/util/` | `src/mongo/util/` | 断言、缓冲区、工具类 |
| `src/mongo/bson/` | `src/mongo/bson/` | BSON 编解码、OID、JSON |
| `src/mongo/db/storage/` | `src/mongo/db/storage/` | RecordStore、KeyString、存储引擎 |
| `src/mongo/db/catalog/` | `src/mongo/db/catalog/` | Database、Collection、IndexCatalog |
| `src/mongo/db/matcher/` | `src/mongo/db/matcher/` | MatchExpression |
| `src/mongo/db/exec/` | `src/mongo/db/exec/` | PlanStage 执行引擎 |
| `src/mongo/db/query/` | `src/mongo/db/query/` | CanonicalQuery、查询规划器 |
| `src/mongo/db/update/` | `src/mongo/db/update/` | 更新操作符 |
| `src/mongo/db/pipeline/` | `src/mongo/db/pipeline/` | 聚合管道 |
| `src/mongo/db/commands/` | `src/mongo/db/commands/` | 命令实现 |
| `src/mongo/db/concurrency/` | `src/mongo/db/concurrency/` | LockManager、Locker |
| `src/mongo/db/repl/` | `src/mongo/db/repl/` | oplog、复制 |
| `src/mongo/rpc/`, `transport/` | 同名 | OP_MSG、网络 |
| `src/mongo/shell/` | mongosh | 交互式 shell |
| `tests/` | `*_test.cpp` | 单元测试（自制 `check.hpp`） |
| `docs/` | — | 每一步的设计与实现文档 |

## 学习计划

每一步：一个 git commit + 一个 tag `step-N` + 一篇文档 `docs/step-NN-<name>.md`。

| Step | 主题 | 主要内容 | 对照 MongoDB 源码 | 状态 |
|------|------|----------|-------------------|------|
| 0 | 项目骨架 | CMake、ErrorCodes/Status/StatusWith、DBException/uassert/invariant、mongod 雏形 | `base/status.h`, `util/assert_util.h` | ✅ [文档](docs/step-00-skeleton.md) |
| 1 | BSON 编码 | BSON 二进制格式、小端、`BufBuilder`、`BSONType`、`BSONObjBuilder`/`BSONArrayBuilder` | `bson/bsontypes.h`, `bsonobjbuilder.h`, `util/builder.h` | ✅ [文档](docs/step-01-bson-builder.md) |
| 2 | BSON 解析 | 零拷贝 `BSONObj`/`BSONElement`、迭代器、`getField`、`validateBSON`、`toString` | `bson/bsonobj.h`, `bsonelement.h`, `bson_validate.h` | ✅ [文档](docs/step-02-bson-parsing.md) |
| 3 | ObjectId 与 JSON | `OID` 生成（时间戳+随机+计数器）、`Timestamp`、`fromjson`（shell 宽松语法、Extended JSON）、`jsonString` | `bson/oid.h`, `bson/json.cpp`, `bson/timestamp.h` | ✅ [文档](docs/step-03-oid-and-json.md) |
| 4 | BSON 比较与字段路径 | 规范类型序、`woCompare`、跨数值类型比较、`FieldRef`、点路径与数组展开 | `bsonelement.cpp`, `db/field_ref.h`, `db/bson/dotted_path_support.h` | ✅ [文档](docs/step-04-compare-and-paths.md) |
| 5 | RecordStore | `RecordId`、`RecordData`、`RecoveryUnit`/`WriteUnitOfWork`、`RecordStore` 接口与内存实现、游标、`KVEngine` | `db/storage/record_store.h`, `recovery_unit.h`, `kv/kv_engine.h` | ✅ [文档](docs/step-05-record-store.md) |
| 6 | Catalog 与基本 CRUD | `NamespaceString`、`Collection`/`CollectionCatalog`/`ServiceContext`、自动 `_id`、insert/find；mini shell 雏形 | `db/catalog/`, `db/namespace_string.h`, `db/ops/insert.cpp` | ✅ [文档](docs/step-06-catalog-and-crud.md) |
| 7 | MatchExpression | `$eq/$ne/$gt/$gte/$lt/$lte/$in/$nin/$exists/$type/$and/$or/$nor/$not/$elemMatch/$size/$regex/$all/$mod`，数组隐式遍历语义 | `db/matcher/` | ✅ [文档](docs/step-07-match-expression.md) |
| 8 | PlanStage 执行引擎 | `WorkingSet`、`work()` 状态机、CollScan/Sort(top-k)/Skip/Limit/Projection、`CanonicalQuery`、`PlanExecutor`、游标 getMore、shell 调用链与 `it` | `db/exec/`, `db/query/plan_executor.h`, `db/cursor_manager.h` | ✅ [文档](docs/step-08-plan-stages.md) |
| 9 | 更新与删除 | 更新树、`$set/$unset/$inc/$mul/$min/$max/$rename/$currentDate/$setOnInsert/$push/$addToSet/$pull/$pullAll/$pop`、`$` 与 `$[]`、替换、upsert、multi、UPDATE/DELETE 阶段 | `db/update/`, `db/exec/update_stage.cpp`, `db/ops/write_ops_exec.cpp` | ✅ [文档](docs/step-09-update-and-delete.md) |
| 10 | 索引 | KeyString 可排序编码、`SortedDataInterface`、`IndexCatalog`、多键索引、唯一/稀疏索引与 DuplicateKey、`createIndex/dropIndex/getIndexes`、IDHACK | `db/storage/key_string.h`, `db/index/`, `db/catalog/index_catalog*` | ✅ [文档](docs/step-10-indexes.md) |
| 11 | 查询规划器 | `IndexBounds`（类型括号、交集、降序）、IXSCAN+FETCH、复合/多键边界、索引提供排序、`MultiPlanStage` 竞赛、`hint()`、explain `winningPlan/rejectedPlans` | `db/query/query_planner.cpp`, `index_bounds_builder.cpp`, `db/exec/multi_plan.cpp` | ✅ [文档](docs/step-11-query-planner.md) |
| 12 | 聚合管道 | `DocumentSource`：`$match/$project/$addFields/$set/$unset/$group/$sort/$limit/$skip/$unwind/$count/$replaceRoot`；表达式与累加器；管道优化与 `$match/$sort/$limit` 下推 | `db/pipeline/` | ✅ [文档](docs/step-12-aggregation.md) |
| 13 | 命令层 | `Command` 注册表、`OpMsgRequest`（含 document sequence）、`ServiceEntryPoint`、约 25 个命令、错误回复与 writeErrors、`DBClientBase`/`DBDirectClient`，shell 全部改走命令 | `db/commands/`, `rpc/op_msg.h`, `db/service_entry_point.cpp` | ✅ [文档](docs/step-13-commands.md) |
| 14 | 网络与 Wire Protocol | `MsgHeader`、OP_MSG 编解码（document sequence、moreToCome、CRC-32C 校验和）、Socket 抽象（Winsock/BSD）、每连接一线程的 `TransportServer`、全局锁、`DBClientConnection` 与 hello 握手、`mongod --port`、`shutdown` 命令 | `transport/`, `rpc/`, `util/net/`, `client/` | ✅ [文档](docs/step-14-wire-protocol.md) |
| 15 | 并发控制 | `LockManager`（IS/IX/S/X、FIFO 队列、超时）、`Locker`（递归、层次检查）、Global/DB/Collection 锁与 `AutoGetCollection`、无文档级锁时集合锁升级为 S/X、查询让步（yield）、游标 pin、`lockInfo` | `db/concurrency/`, `db/db_raii.*` | ✅ [文档](docs/step-15-concurrency.md) |
| 16 | 持久化 | `DurableKVEngine`：内存表 + redo-only journal（CRC、LSN、撕裂尾部检测、group commit）+ 原子 checkpoint + 启动恢复；`_mdb_catalog` 持久目录与 `loadCatalog`；`--dbpath`、`fsync` 命令 | `db/storage/durable/`, `db/storage/durable_catalog.*` | ✅ [文档](docs/step-16-persistence.md) |
| 17 | 复制 | `local.oplog.rs` 与 `OpObserver`（同一 unit of work 写 oplog）、oplog slot 与可见性时间戳、幂等 `applyOplogEntry`、`BackgroundSync` 拉取应用、`--replSet` / `--syncFrom`、`NotWritablePrimary`、`replSetGetStatus`（无选举） | `db/repl/` | ✅ [文档](docs/step-17-replication.md) |

计划会随学习进展调整，调整时会在此表中注明。

## MongoDB 一次查询的全景（我们要逐步实现的流水线）

```
客户端 OP_MSG 字节流
  │  transport / rpc                       (Step 14)
  ▼
OpMsgRequest {find: "users", filter: {...}}
  │  ServiceEntryPoint → Command 分发      (Step 13)
  ▼
CanonicalQuery（MatchExpression + 投影 + 排序） (Step 7, 11)
  │  QueryPlanner：选索引、生成候选计划    (Step 10, 11)
  ▼
PlanStage 树（IXSCAN → FETCH → SORT → PROJECTION） (Step 8)
  │  PlanExecutor 逐个 work()，读 RecordStore / 索引 (Step 5, 10)
  ▼
BSON 文档 → 游标批次 → OP_MSG 回复           (Step 1-4)
```
