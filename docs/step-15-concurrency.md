# Step 15：并发控制

## 目标

Step 14 的服务器已经是多线程的，但所有请求都排队经过一把全局 `std::mutex`。本步用 MongoDB 的**多粒度锁**取代它：

- 不同集合上的写入可以并行；
- 同一集合上的多个读操作可以并行；
- 写操作不会被源源不断的读操作饿死；
- 长查询会定期**让出（yield）**锁，让写操作插进来。

```
线程 A: find test.c（扫描 100 万条）  ──持有 Global IS, Database IS, Collection S──┐ 每 1000 次 work() 让步一次
线程 B: insert test.d                ──Global IX, Database IX, Collection X──       │ 与 A 完全并行
线程 C: insert test.c                ──等 A 让步时拿到 Collection X──────────────────┘
线程 D: drop test.c                  ──要 Database X，等所有人退出 test 库────────────
```

## MongoDB 是怎么做的

| MongoDB | mini-mongo | 简化 |
|---------|-----------|------|
| `concurrency/lock_manager_defs.h`（`LockMode`、冲突表、`ResourceId`） | `db/concurrency/lock_manager_defs.{h,cpp}` | ResourceId 保留名字而不是 64 位哈希 |
| `concurrency/lock_manager.cpp`（分桶的 `LockHead`、conflict queue） | `db/concurrency/lock_manager.{h,cpp}` | 单个 mutex + 一个条件变量；不支持锁转换（upgrade） |
| `concurrency/lock_state.cpp`（`LockerImpl`） | `db/concurrency/locker.{h,cpp}` | 没有票据（ticket）限流、没有中断 |
| `concurrency/d_concurrency.h`（`Lock::GlobalLock/DBLock/CollectionLock`） | `db/concurrency/d_concurrency.{h,cpp}` | — |
| `db_raii.h`（`AutoGetCollection`、`AutoGetCollectionForRead`） | `db/db_raii.{h,cpp}` | 只有 `AutoGetCollection` |
| `query/plan_yield_policy.cpp`、`query_knobs.idl` | `PlanExecutor::yield()`、`query/query_knobs.h` | 只有 YIELD_AUTO；写操作不让步 |
| `ClientCursorPin`、`CursorInUse` | `cursor_manager.{h,cpp}` | — |
| `lockInfo` 命令 | `generic_commands.cpp` | 只显示 mode 和 lockerId |
| MMAPv1 的集合锁升级（4.2 删除），WiredTiger 的文档级并发 | `KVEngine::supportsDocLocking()` = false | 内存引擎没有文档级并发控制 |

## 设计

### 1. 四种锁模式

| 模式 | 含义 | 典型用途 |
|------|------|---------|
| IS | 意向共享：我要读下面的某个东西 | 查询对 Global、Database 加 IS |
| IX | 意向排他：我要写下面的某个东西 | 写入对 Global、Database 加 IX |
| S | 共享：读整个资源 | 无文档级锁时，读集合加 S |
| X | 排他：写整个资源 | 建/删集合时对 Database 加 X |

冲突表（`-` 表示冲突，即不能同时授予）：

```
          IS   IX   S    X
     IS   ok   ok   ok   -
     IX   ok   ok   -    -
     S    ok   -    ok   -
     X    -    -    -    -
```

关键是：**意向锁之间永不冲突**。两个写入分别在 test.a 和 test.b 上，它们在 Global 和 Database 上都只持有 IX，所以互不阻塞，只在 Collection 这一层才可能碰撞。而 `drop test.c` 要 Database X，它和所有 IS/IX 冲突，于是要等 test 库里的所有操作退出。

"意向锁"这一层回答的是：**怎样在不检查每个子资源的情况下，知道一个粗粒度锁能不能加。** 想给 test 库加 X，只需看 Database 资源上有没有别人的锁，不必遍历每个集合。

`isModeCovered(requested, held)`：持有 X 时再要 S 不需要等待（X 已经覆盖了 S），只记一次递归计数。IX 和 S 互不覆盖，谁也不比谁强。

### 2. LockManager：队列与公平

每个资源一个 `LockHead`：已授予列表、每种模式的授予计数、FIFO 等待队列。

```
lock(resource, mode):
    if 队列为空 且 mode 与所有已授予模式兼容: 立即授予
    else: 排到队尾，等待

unlock / 超时撤回:
    从队首开始依次授予，遇到第一个仍然冲突的请求就停
```

**为什么新来的 S 请求在 S 已授予时也要排队？** 如果只看兼容性，读者源源不断地进来，排在队里的 X 永远等不到所有 S 都释放，这就是**写饿死**。严格 FIFO 让队里已经有 X 时，后来的 S 排到它后面（`testFifoPreventsWriterStarvation`）。

**超时**：`Locker::setMaxLockTimeout` 让请求最多等一段时间，然后抛出 `LockTimeout (24)`。撤回一个排在队首的请求可能让后面的请求变得可以授予，所以撤回后也要调用一次 `grantPending()`。

MongoDB 的 LockManager 把资源分散到 128 个桶里、每个桶一把 mutex，并且只唤醒被授予的那一个等待者。mini-mongo 用一把 mutex 加一个 `notify_all` 的条件变量：简单，但等待者多时会有"惊群"。

### 3. Locker：一个操作的锁

每个 `OperationContext` 有一个 `Locker`（`opCtx->lockState()`），它负责 LockManager 不管的那些按操作区分的事：

- **递归**：同一个操作再次锁同一个资源，如果已持有的模式覆盖了新模式，只增加计数。`createCollection` 内部会加 Database X，调用它的 `createIndexes` 已经持有 Database X，这样不会自己等自己。
- **不支持升级**：持有 IS 再要 X 会抛 InternalError。两个都持有 S、都想升级到 X 的操作必然死锁，所以调用者必须一开始就要足够强的模式（见下面"插入时自动建集合"）。
- **层次检查**：持有 Collection 锁时去锁 Database 会抛出 InternalError。所有操作都按 Global → Database → Collection 的顺序加锁，不可能形成环，也就**不需要死锁检测**。MongoDB 在 MMAPv1 时代有死锁检测，后来也删掉了。
- **让步**：`saveLockStateAndUnlock` 释放全部锁并记成快照，`restoreLockState` 按层次顺序重新加回来。只要有锁被递归持有就不能让步（`canSaveLockState()`），因为外层调用者还依赖着那把锁。

### 4. RAII 锁与 AutoGetCollection

```cpp
Lock::DBLock dbLock(opCtx, "test", MODE_X);          // 自动加 Global IX，再加 {Database: test} X
AutoGetCollection autoColl(opCtx, nss, MODE_IS);     // Global IS → Database IS → Collection IS(→S)
const Collection* collection = autoColl.getCollection();
```

`DBLock` 根据模式自动加全局意向锁：IS/S 对应 Global IS，IX/X 对应 Global IX。`CollectionLock` 要求数据库已经被锁住（invariant）。

**没有文档级锁时的升级**：Ephemeral 引擎的 `std::map` 不能被两个线程同时写，也不能一边写一边读。所以 `KVEngine::supportsDocLocking()` 返回 false，`CollectionLock` 把 IS 变成 S、IX 变成 X。这正是 MongoDB 3.x 对 MMAPv1 的做法：集合级锁，同一集合的读者可以并行，写者轮流进入。WiredTiger 支持文档级并发，所以集合上只加意向锁，同一集合的多个写入也能并行，写冲突由存储引擎检测（WriteConflictException 后重试）。

### 5. 每个操作加什么锁

| 操作 | 锁 |
|------|----|
| find / getMore / count / distinct / aggregate / listIndexes / explain | `AutoGetCollection(MODE_IS)`：集合 S |
| insert / update / delete | `AutoGetCollection(MODE_IX)`：集合 X |
| create / drop 集合、dropDatabase、createIndexes / dropIndexes | Database X |
| listCollections | Database IS |
| listDatabases | 一次只锁一个数据库（IS），每个集合再加 IS，读 dataSize |
| ping、hello、buildInfo、lockInfo、shutdown | 不加锁 |

几个值得注意的地方：

- **插入时自动建集合**：先用 IX 试；集合不存在时释放全部锁，改拿 Database X，**重新检查**集合是否存在（别的线程可能刚刚建好），再建集合并插入。这是"不能升级锁"的标准解法：释放，用更强的模式重来，然后重新验证。
- **upsert**：update 部分在集合 IX 下进行；没有匹配需要插入时，先释放锁，再调用 `Helpers::insert`（它可能要建集合）。因此两个同时执行、查询条件相同的 upsert 可能都插入。MongoDB 也是这样，只有唯一索引能防止重复。
- **createIndexes 是前台建索引**：整个过程持有 Database X，期间这个库里的所有读写都被阻塞。这就是 MongoDB 4.2 之前臭名昭著的 "foreground index build"。4.2 起改成只在开始和结束时短暂加强锁、中间用 IX 并处理并发写入的混合式构建。
- **dropCollection 时为什么不会有查询正在使用这个集合？** 因为任何查询都在 Database 上持有 IS，而 drop 需要 Database X。让步中的查询则在恢复时重新查 catalog、比对 UUID，发现集合已被删除时抛出 `QueryPlanKilled`。

### 6. 锁以外的共享状态

锁只保护集合里的数据。其他被多个线程共享、但不属于任何一个集合的结构，各自用一把小 mutex：

| 结构 | 为什么需要自己的 mutex |
|------|---------------|
| `CollectionCatalog` 的 map | test 库建集合（test X）的同时，other 库在查 catalog（other IS），两者不冲突，却在访问同一个 map |
| `EphemeralKVEngine` 的 ident 表 | 同理 |
| `CursorManager` | 所有连接共享 |
| `ServiceContext::nextIdent_` | 改成 `std::atomic` |

返回的 `Collection*` 本身不受 catalog mutex 保护，它的有效期由调用者持有的数据库或集合锁保证。

### 7. 查询让步（yield）

```cpp
PlanExecutor::getNext():
    loop:
        maybeYield()       // 每 internalQueryExecYieldIterations(1000) 次 work() 或 10ms 一次
        root->work()
```

```
yield():
    root->saveState()                     记住位置（RecordId / 索引 key）
    locker->saveLockStateAndUnlock()      释放 Collection S、Database IS、Global IS
    std::this_thread::yield()             让等待的写者进来
    locker->restoreLockState()            按层次重新加锁（可能等待）
    root->restoreState()                  重新查集合与索引（UUID / ident 不同 → QueryPlanKilled），游标重新定位
```

前面实现的 `PlanStage::saveState/restoreState`，以及存储游标"按上次返回的 RecordId 重新定位"的设计，就是为这一刻准备的。让步之后查询能看到期间别的操作写入的数据：**MongoDB 的读不是快照隔离的**（`testQueryYieldsToWriter` 中，让步时插入的文档也被扫描到了）。使用 WiredTiger 时，两次让步之间读的是同一个快照，跨越让步则可能看到新数据，除非使用 readConcern "snapshot"。

不让步的情况：

- 处于 WriteUnitOfWork 中；
- 有锁被递归持有；
- 根本没持有锁（这时也就没有什么可让的）；
- 写操作：mini-mongo 的 update/delete 不经过 PlanExecutor，所以不会让步。MongoDB 的写也会让步，恢复后要检查当前文档是否仍然匹配查询（"ensureStillMatches"），mini-mongo 省略了这一点。

### 8. 游标 pin

两个客户端可能拿着同一个 cursorId 同时发 getMore，或者在 getMore 进行中发 killCursors。`CursorManager::pinCursor` 给游标加独占标记：

- 第二个 getMore 得到 `CursorInUse (143)`；
- 对一个已被 pin 的游标执行 killCursors，只会把它标记为 `killPending`，等 pin 释放时再销毁。

getMore 里先 pin 游标，再加集合锁；离开时先释放锁，再释放 pin。

### 9. lockInfo

```
> db.adminCommand({lockInfo: 1})
{ lockInfo: [ { resourceId: "{Collection: test.c}",
                granted: [ { mode: "X", lockerId: 7 } ],
                pending: [ { mode: "S", lockerId: 9 } ] }, ... ], ok: 1 }
```

`lockInfo` 本身不加任何锁，所以即使服务器被锁卡住，也总能执行它来查看谁在等谁。

## 文件清单

| 文件 | 内容 |
|------|------|
| `db/concurrency/lock_manager_defs.{h,cpp}` | `LockMode`、冲突表、覆盖表、`ResourceId` |
| `db/concurrency/lock_manager.{h,cpp}` | 授予 / 排队 / 超时 / `getLockInfo` |
| `db/concurrency/locker.{h,cpp}` | 递归、层次检查、超时、save/restore |
| `db/concurrency/d_concurrency.{h,cpp}` | `Lock::GlobalLock/DBLock/CollectionLock` |
| `db/db_raii.{h,cpp}` | `AutoGetCollection` |
| `db/operation_context.{h,cpp}` | 持有 `Locker` |
| `db/service_context.h` | `LockManager`，删除全局 mutex |
| `db/query/query_knobs.h` | 让步的频率参数 |
| `db/query/plan_executor.{h,cpp}` | `maybeYield` / `yield` / `numYields` |
| `db/cursor_manager.{h,cpp}` | mutex、`ClientCursorPin`、`killPending` |
| `db/catalog/collection_catalog.*`、`storage/ephemeral/ephemeral_kv_engine.*` | 内部 mutex |
| `storage/kv/kv_engine.h` | `supportsDocLocking()` |
| `catalog/create_collection.cpp`、`create_indexes.cpp`、`dbhelpers.cpp`、`ops/write_ops.cpp`、`pipeline/pipeline.cpp`、`query/find.cpp`、`commands/*.cpp` | 各操作加锁 |
| `base/error_codes.h` | `LockTimeout (24)`、`CursorInUse (143)` |
| `tests/test_lock_manager.cpp`、`tests/test_concurrency.cpp` | 新测试 |

## 验证

```bash
cmake --build build -j 8
ctest --test-dir build           # 46 个测试全部通过
```

- `test_lock_manager`：
  - 冲突表与覆盖表逐项核对；
  - 兼容模式共享资源；
  - X 等待 S 释放；
  - FIFO 防止写饿死；
  - 超时撤回后，后来的请求不再被它挡住；
  - 8 个线程用 X 锁保护一个非原子计数器；
  - Locker 的递归、升级拒绝、层次检查；
  - `DBLock` 自动加全局意向锁；
  - IS→S、IX→X 升级；
  - 同库不同集合的写入互不阻塞，同一集合、整个库则会冲突（`LockTimeout`），其他库不受影响；
  - save/restore。
- `test_concurrency`：
  - 查询让步时插入的写者不需要等待，且扫描能看到新文档；
  - 让步时删除集合，查询得到 `QueryPlanKilled`；
  - 不让步时读者挡住写者；
  - 游标 pin 与 `CursorInUse`、pin 期间被 kill；
  - `lockInfo` 显示已授予的 X 和等待中的 S；
  - 混合负载：4 个写线程、2 个带 getMore 的读线程，加一个不停建/删集合、索引、数据库的线程。让步频率调到每 5 次 work() 一次；最后检查计数正确、没有残留的锁和游标。

  连续运行 15 次，没有失败。

## 思考题

1. 为什么意向锁之间互不冲突？如果没有 IS/IX，只有 S/X，"给 test 库加 X"要怎么判断能不能加？
2. 严格 FIFO 防止了写饿死，但有什么代价？MongoDB 的 `compatibleFirst` 模式是为哪种资源准备的？
3. 为什么 Locker 拒绝锁升级，而不是像 MongoDB 那样支持 conversion？两个持有 S 的操作同时要升级到 X 会怎样？
4. 插入时自动建集合要先释放 IX 再拿 X，中间别人可能已经建好了集合。如果不重新检查会发生什么？
5. yield 之后查询可能看到新插入的文档，也可能看不到某个被删除的文档。对于 `sort` 之后的结果，会不会出现同一文档返回两次？（提示：一个 update 把文档挪到了索引扫描的前方。）
6. 换成支持文档级锁的引擎后，同一集合的两个写入都只持有集合 IX，靠什么防止它们同时改同一个文档？

## 下一步

Step 16：持久化。实现一个落盘的存储引擎：

- 记录和索引写入数据文件；
- 预写日志（journal / WAL）：先写日志，提交后才确认；
- checkpoint；
- 启动时从最近的 checkpoint 加日志恢复。

这里会借鉴 WiredTiger 的思想并大幅简化。到那时，mongod 重启后数据不再丢失。
