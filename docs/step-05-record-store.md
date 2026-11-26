# Step 5：存储引擎接口与内存 RecordStore

## 目标

MongoDB 的查询层与存储引擎（WiredTiger）之间隔着一层很薄的抽象。这一步实现它：

1. `RecordId`：记录在集合内的地址。
2. `RecordData` / `Record`：一条记录的字节。
3. `RecoveryUnit` + `WriteUnitOfWork`：存储事务——要么全部提交，要么全部回滚。
4. `OperationContext`：一次数据库操作的上下文（目前只携带 RecoveryUnit）。
5. `RecordStore` + `SeekableRecordCursor`：一张"表"的增删改查与遍历接口。
6. `KVEngine`：按 ident（表名）创建、获取、删除 RecordStore。
7. 内存实现：`EphemeralRecordStore`、`EphemeralKVEngine`。

## MongoDB 是怎么做的

| MongoDB | mini-mongo | 简化 |
|---------|-----------|------|
| `db/record_id.h`（int64 或字符串两种形式） | `db/record_id.h` | 只有 int64 |
| `db/storage/record_data.h` | 同名 | 相同 |
| `db/storage/recovery_unit.{h,cpp}`（快照、读时间戳、prepare、两阶段提交…） | 同名 | 只有 UOW 生命周期与 Change 回调 |
| `db/storage/write_unit_of_work.{h,cpp}` | 同名 | 嵌套计数不经过 Locker |
| `db/operation_context.h` | 同名 | 只有 RecoveryUnit |
| `db/storage/record_store.h`（NVI：`insertRecords` → `doInsertRecords`） | 同名 | 纯虚接口，单条插入 |
| `db/storage/kv/kv_engine.h` | 同名 | 5 个方法 |
| `db/storage/wiredtiger/*`、已删除的 `ephemeral_for_test` | `db/storage/ephemeral/*` | `std::map` 实现 |

## 分层

```
           Collection / Index（Step 6、10）  ← 知道 BSON、名字、_id
──────────────────────────────────────────────
  RecordStore     SortedDataInterface（Step 10）  ← 只知道字节和 RecordId
──────────────────────────────────────────────
                 KVEngine（ident → 表）
──────────────────────────────────────────────
      WiredTiger B-Tree / mini-mongo 的 std::map
```

`RecordStore` 不知道 BSON：它只存字节串。BSON 的解析、`_id`、大小限制都在上层。
这让存储引擎可以替换（MongoDB 历史上有 MMAPv1、WiredTiger、inMemory、ephemeralForTest）。

## 设计

### 1. RecordId

```cpp
class RecordId { long long repr_ = 0; };   // 0 = null；用户记录 > 0
```

- 在一个集合内唯一，**单调递增、永不复用**（即使插入被回滚）。复用会让"旧 RecordId 指向新文档"，
  对仍持有旧 RecordId 的索引条目或游标是灾难。
- 用户看不到它；索引条目是 `(key, RecordId)`，`_id` 索引把 `_id` 映射到 RecordId（Step 10）。
- WiredTiger 中它就是表的 int64 主键，所以按 RecordId 顺序遍历 ≈ 按插入顺序遍历——这就是"自然顺序"（`$natural`）。
- MongoDB 5.3+ 的聚簇集合用 `_id` 本身（字符串形式）作 RecordId，我们不实现。

### 2. RecoveryUnit 与 WriteUnitOfWork

```cpp
{
    WriteUnitOfWork wuow(opCtx);
    rs->insertRecord(opCtx, ...);      // 写记录
    index->insert(opCtx, ...);          // 写索引（Step 10）
    wuow.commit();                      // 没有 commit 就析构 → 全部回滚
}
```

这保证了"文档和它的所有索引条目要么都在、要么都不在"。

**Change 机制**：每个修改向 RecoveryUnit 注册一个 `Change{commit(), rollback()}`：

```
commitUnitOfWork:  按注册顺序调用 commit()
abortUnitOfWork:   按注册的**逆序**调用 rollback()
```

为什么必须逆序？考虑同一个 UOW 中把记录 A 更新为 B、再更新为 C：

| 回滚顺序 | 过程 | 结果 |
|---------|------|------|
| 逆序 | 撤销 B→C（恢复 B），撤销 A→B（恢复 A） | A ✓ |
| 正序 | 撤销 A→B（恢复 A），撤销 B→C（恢复 B） | B ✗ |

再如"建表 → 往表里插入 → 回滚"：逆序保证先撤销插入（表还在），再删除表。
`testUpdateRollbackRestoresInReverseOrder` 和 `testEngineCreateAndDrop` 覆盖这两种情况。

**嵌套**：只有最外层 `WriteUnitOfWork` 真正 begin/commit RecoveryUnit。辅助函数可以随意开自己的 WUOW，
不必关心调用者是否已经开了一个。内层 commit 不提交任何东西；外层回滚会连同内层"已提交"的工作一起撤销。

**两种引擎、两种用法**：

| 引擎 | 未提交的写 | Change 用来做什么 |
|------|-----------|------------------|
| WiredTiger | 留在 WT 事务里，abort 时 WT 自己丢弃 | 撤销**内存中的副作用**（如 catalog 缓存、计数器） |
| mini-mongo 内存引擎 | **立即生效**到 `std::map` | 撤销数据本身（undo log） |

我们的方案就是经典的 **undo log**：先改、记录如何撤销。它没有隔离性——其他操作能看到未提交的写。
WiredTiger 提供快照隔离（MVCC）。在 Step 15 引入锁之前，我们只有单线程，所以这还不是问题。

### 3. RecordStore 接口

```cpp
class RecordStore {
    virtual long long numRecords(opCtx) const;
    virtual long long dataSize(opCtx) const;
    virtual bool findRecord(opCtx, id, RecordData* out) const;
    virtual StatusWith<RecordId> insertRecord(opCtx, data, size);
    virtual Status updateRecord(opCtx, id, data, size);
    virtual void deleteRecord(opCtx, id);
    virtual Status truncate(opCtx);
    virtual unique_ptr<SeekableRecordCursor> getCursor(opCtx, bool forward) const;
};
```

所有写操作都要求在 UOW 中（`invariant`）。MongoDB 中这条规则由 Locker 检查（"写操作必须在 WriteUnitOfWork 内"）。

### 4. 内存实现

```cpp
std::map<RecordId, StoredRecord{SharedBuffer buffer; int size;}> records_;
```

- **每条记录一个不可变的 SharedBuffer**：更新时换一个新 buffer，而不是原地修改。
  之前拿到的 `RecordData` 共享旧 buffer 的引用计数，仍然有效且看到旧版本——
  这是 copy-on-write，也是 MVCC 的雏形（`testUpdate` 验证）。
- **回滚处理器**：insert 注册 `erase(id)`；update 注册"放回旧 buffer"；delete 注册"重新插入旧 buffer"；
  truncate 把整个 map 移到一个 `shared_ptr` 里，回滚时换回来。

### 5. 游标与 save / restore

```cpp
class SeekableRecordCursor {
    optional<Record> next();
    optional<Record> seekExact(id);
    void save();      // 让出锁之前调用
    bool restore();   // 重新获得锁之后调用
};
```

MongoDB 的查询执行会定期**让出（yield）**锁，让其他操作有机会写入。让出期间游标底下的数据可能被修改，
所以游标要 `save()` 自己的位置（记住最后返回的 RecordId），之后 `restore()` 重新定位：
**从最后返回的记录之后继续**，即使那条记录已被删除。

我们的实现更简单：游标根本不持有 map 迭代器，每次 `next()` 都用 `upper_bound(lastId)` 重新定位。
代价是每条记录 O(log n)，好处是对并发增删天然免疫，`save/restore` 是空操作。
`testCursorSurvivesConcurrentChanges` 删除了游标当前所在的记录和下一条记录，又追加了一条，游标正确地返回 "c"、"d"。

游标一旦到达末尾就保持在末尾（与 WiredTiger 游标一致）；要看到新插入的记录需要新开游标。
可追加游标（tailable cursor，用于 oplog）会专门处理这个问题。

### 6. KVEngine 与延迟删除

```cpp
class KVEngine {
    unique_ptr<RecoveryUnit> newRecoveryUnit();
    Status createRecordStore(opCtx, ident);   // 回滚时删除
    RecordStore* getRecordStore(ident);
    Status dropIdent(opCtx, ident);           // 提交时才真正删除
    vector<string> getAllIdents() const;
};
```

**为什么删除要延迟到提交**：如果 `dropIdent` 立刻删除数据，UOW 回滚时就得把整张表恢复回来——代价巨大。
推迟到 `onCommit` 后，回滚时什么都不用做。MongoDB 更进一步：提交后表也不立刻删，而是进入"drop-pending"状态，
等到没有任何快照还可能读它时才由后台线程真正删除。

ident 是存储引擎层的表名（如 WiredTiger 的 `collection-7-123456789`）；
集合名 `test.users` 到 ident 的映射由 catalog 维护（Step 6）。这样重命名集合不需要移动数据。

## 文件清单

```
src/mongo/db/record_id.h
src/mongo/db/operation_context.h
src/mongo/db/storage/record_data.h                    RecordData, Record
src/mongo/db/storage/recovery_unit.{h,cpp}            RecoveryUnit, Change, onCommit/onRollback
src/mongo/db/storage/write_unit_of_work.{h,cpp}       WriteUnitOfWork（可嵌套）
src/mongo/db/storage/record_store.{h,cpp}             RecordStore, SeekableRecordCursor
src/mongo/db/storage/kv/kv_engine.h                   KVEngine
src/mongo/db/storage/ephemeral/ephemeral_record_store.{h,cpp}
src/mongo/db/storage/ephemeral/ephemeral_kv_engine.{h,cpp}
tests/test_recovery_unit.cpp                          提交/回滚顺序、异常回滚、嵌套
tests/test_record_store.cpp                           CRUD、回滚、id 不复用、游标、截断、引擎
```

## 验证

```bash
cmake --build build && ctest --test-dir build --output-on-failure
# 100% tests passed out of 19，零警告
```

## 思考题

1. 如果 RecordId 在回滚后被复用，构造一个会出错的场景（提示：另一个操作的游标已经 `save()` 在该 RecordId 上）。
2. 为什么 `Change::rollback()` 不允许抛异常？如果回滚到一半失败，数据处于什么状态？
3. 我们的游标每次 `next()` 都重新查找。WiredTiger 的游标持有 B 树中的位置，`restore()` 时需要做什么？
4. undo log（我们）和 MVCC（WiredTiger）在"读不阻塞写"这一点上有什么根本区别？

## 下一步

Step 6：Catalog 与基本 CRUD——`NamespaceString`、`Database` / `Collection` / `CollectionCatalog`，
插入时自动补 `_id`、校验 16MB 上限，以及一个能执行 `db.users.insertOne({...})` 和 `find()` 的 mini shell。
