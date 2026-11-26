# Step 10：索引

## 目标

```
test> db.p.insertMany([{_id: 1, sku: 'a', tags: ['x', 'y']}, {_id: 2, sku: 'b'}])
test> db.p.createIndex({sku: 1}, {unique: true})
sku_1
test> db.p.createIndex({tags: 1})
tags_1
test> db.p.getIndexes()
[ { v: 2, key: { _id: 1 }, name: "_id_" }, { v: 2, key: { sku: 1 }, name: "sku_1", unique: true }, { v: 2, key: { tags: 1 }, name: "tags_1" } ]
test> db.p.insertOne({sku: 'a'})
MongoServerError[DuplicateKey]: E11000 duplicate key error collection: test.p index: sku_1 dup key: { sku: "a" }
test> db.p.find({_id: 2}).explain()
{ ..., executionStages: { stage: "IDHACK", keysExamined: 1, docsExamined: 1, ... } }
test> db.p.dropIndex('tags_1')
{ nIndexesWas: 3, ok: 1 }
```

本步建立索引的**存储与维护**：每个集合自动拥有 `_id` 索引；用户可以创建升序/降序、复合、唯一、稀疏索引；数组字段自动成为多键索引；所有写操作都在同一个 WriteUnitOfWork 里同步维护索引。`_id` 查重从全表扫描变成一次索引点查，`{_id: v}` 查询走 IDHACK。

用索引回答一般查询（IXSCAN + FETCH、选择索引）是 Step 11 查询规划器的工作。

## MongoDB 是怎么做的

| MongoDB | mini-mongo | 简化 |
|---------|-----------|------|
| `db/storage/key_string.{h,cpp}`（KeyString V1 + TypeBits） | `db/storage/key_string.{h,cpp}` | 数字固定 17 字节；不记 TypeBits，改为保存 BSON 键 |
| `bson/ordering.h` | `bson/ordering.h` | — |
| `db/storage/sorted_data_interface.h` | `db/storage/sorted_data_interface.h` | 无 bulk builder、无 setEndPosition |
| WiredTiger 索引表（`wiredtiger_index.cpp`） | `db/storage/ephemeral/ephemeral_sorted_data_interface.*`（`std::map<string, BSONObj>`） | 内存 |
| `db/index/btree_key_generator.cpp` | `db/index/btree_key_generator.*` | 不支持位置路径 `a.0.b` |
| `db/index/index_access_method.cpp`（`SortedDataIndexAccessMethod`） | `db/index/index_access_method.*` | 只有 btree 一种 |
| `db/index/index_descriptor.cpp` | `db/index/index_descriptor.*` | — |
| `db/catalog/index_catalog_impl.cpp`、`index_catalog_entry_impl.cpp` | `db/catalog/index_catalog.*` | 索引在前台同步构建 |
| `db/catalog/index_key_validate.cpp` | `db/catalog/index_key_validate.*` | 只认 `key/name/v/unique/sparse` |
| `commands/create_indexes_cmd.cpp`、`catalog/drop_indexes.cpp` | `db/catalog/create_indexes.*` | 无两阶段索引构建 |
| `db/exec/idhack.cpp` | `db/exec/idhack.*` | — |

## 设计

### 1. 分层

```
Collection::insertDocument / updateDocument / deleteDocument
        │
        ▼
IndexCatalog              每个集合一份：有哪些索引；"全部索引一起改，要么都不改"
  └─ IndexCatalogEntry    一个索引：IndexDescriptor + IndexAccessMethod + multikey 状态
       └─ IndexAccessMethod   文档 → 键（BtreeKeyGenerator）→ KeyString；唯一性检查
            └─ SortedDataInterface   存储引擎：有序的 KeyString 集合（不懂 BSON）
```

和 Step 5 的 RecordStore 一样，存储引擎只看到字节串；"文档有哪些键""键是否重复"都由上层决定。

### 2. KeyString：让 memcmp 等于 BSON 比较

B 树（WiredTiger 或这里的 `std::map`）只会比较字节。KeyString 把 BSON 键编码成字节串，使

```
memcmp(KS(a), KS(b))  的符号  ==  a.woCompare(b, ordering)  的符号
```

格式：

```
<值1><值2>...[kLess=01 | kGreater=FE] kEnd=04 [RecordId 8 字节大端]
```

每个值以**类型字节**开头，取自 MongoDB 的 `CType`，顺序就是 BSON 跨类型顺序：

| 类型 | 字节 | 内容 |
|------|------|------|
| MinKey | 10 | — |
| undefined | 15 | — |
| null / 缺失 | 20 | — |
| 数字 | 30–51 | 见下 |
| string / symbol | 60 | 字节，`00` 转义为 `00 FF`，以 `00` 结尾 |
| object | 70 | 每个字段：通用类型字节 + 字段名 + `00` + 值；以 `00` 结尾 |
| array | 80 | 每个元素的值；以 `00` 结尾 |
| binData | 90 | 4 字节长度 + 子类型 + 数据 |
| ObjectId | 100 | 12 字节 |
| bool | 110 / 111 | — |
| date | 120 | 毫秒，翻转符号位后大端 |
| timestamp | 130 | 8 字节大端 |
| regex | 140 | pattern `00` flags `00` |
| code | 160 | 同 string |
| MaxKey | 240 | — |

几个要点：

- **大端 + 翻转符号位**：有符号整数 `x ^ 0x8000…` 后按无符号大端写出，字节序就等于数值序。
- **字符串里的 `00`**：转义为 `00 FF`，终止符 `00` 后面跟的是下一个值的类型字节（≥ 10）或 `kEnd`（4），都小于 `FF`，所以 `"a" < "a\0" < "ab"`。
- **对象按（类型，字段名，值）比较**：字段名前写一个"通用"类型字节（所有数字都是 30），这与 `BSONObj::woCompare` 先比规范类型、再比字段名、最后比值的规则一致。若直接用数字的细分类型字节，`{a: 5}` 会排在 `{b: -1}` 之后，就错了。
- **降序字段**：把这个值的**每个字节取反**。`{a: 1, b: -1}` 只有 b 的部分取反。
- **字段名不参与**：键 `{"": 1, "": "x"}` 只编码值。

#### 数字

`1`、`1.0`、`NumberLong(1)` 必须是同一个键（否则唯一索引会放过 `{_id: 1}` 和 `{_id: 1.0}`）。所有数字共用一种编码：

```
NaN           → 30
≤ -2^63 / -Inf → 31  + 取反(|x| 的 double 位模式)
负数           → 32  + 取反(整数部分 8 字节 + 小数部分的 double 位模式 8 字节)
0 / -0.0       → 41
正数           → 50  + 整数部分 8 字节 + 小数部分的 double 位模式 8 字节
≥ 2^63 / +Inf  → 51  + |x| 的 double 位模式
```

- 非负 double 的 IEEE 754 位模式按无符号比较就是数值序，所以小数部分可以直接写位模式。
- `std::modf` 拆分整数与小数是**精确**的；只要 |x| < 2^63，整数部分就能无损放进 uint64。这样 `long` 的 `2^53+1` 和最接近它的 double 也能正确排序。
- 负数存"绝对值取反"：绝对值越大，字节越小。

MongoDB 用 22 个细分类型让小整数只占 1–2 字节，并且另存 **TypeBits** 记录原始类型（int 还是 double），这样能从 KeyString 还原出 BSON（覆盖查询要用）。mini-mongo 的条目 value 直接存 BSON 键，代替 TypeBits。

`test_key_string` 用 70 多个刁钻值（NaN、±Inf、`-2^63`、`2^63`、`"a\0"`、嵌套对象、各种 binData……）两两比较，断言升序和降序下 KeyString 的顺序都与 `woCompare` 一致。

#### 判别字节与 RecordId

非唯一索引里可能有很多相同的键，所以存储的条目是"键 + RecordId"，相同键按 RecordId 排序。查询边界不带 RecordId，而是用判别字节决定落在等值条目的哪一侧：

```
KS(5, kExclusiveBefore) = …05… 01 04       < 所有 (5, rid)
存储的条目              = …05… 04 <rid>
KS(5, kExclusiveAfter)  = …05… FE 04       > 所有 (5, rid)
```

Step 11 的索引扫描会用它们表达 `$gt` / `$gte` 之类的边界。

### 3. SortedDataInterface

```cpp
void insert(opCtx, keyStringWithRid, bsonKey);   // 已存在则什么都不做
void unindex(opCtx, keyStringWithRid);
Status dupKeyCheck(opCtx, keyStringWithRid);     // 同键、不同 RecordId → DuplicateKey
std::optional<RecordId> findLoc(opCtx, keyWithoutRid);
std::unique_ptr<Cursor> newCursor(opCtx, forward);  // seek / next / save / restore
```

内存实现就是 `std::map<std::string, BSONObj>`，写操作立即生效并登记回滚动作（同 Step 5）。游标每次从"上次返回的 KeyString"重新定位，所以在 save/restore 之间插入、删除条目也不会失效。

MongoDB 的唯一索引（4.2+ 格式）把 RecordId 放在 value 里，key 只有索引键；mini-mongo 两种索引用同一种格式，查重时扫描"键前缀相同"的条目。

### 4. 键生成：多键与平行数组

`BtreeKeyGenerator` 照搬 MongoDB 的递归算法：沿每个字段路径前进，直到路径结束或遇到数组；遇到数组就对**每个元素**递归一次。

| 键模式 | 文档 | 键 |
|--------|------|----|
| `{a: 1}` | `{}` | `(null)` |
| `{a: 1}` | `{a: [1, 2, 1]}` | `(1) (2)`（去重后） |
| `{a: 1}` | `{a: []}` | `(undefined)` |
| `{a: 1}` | `{a: [[1, 2], 3]}` | `([1, 2]) (3)`，嵌套数组整体作为值 |
| `{"a.b": 1}` | `{a: [{b: 1}, {b: [2, 3]}, {c: 1}]}` | `(1) (2) (3) (null)` |
| `{"a.b": 1, "a.c": 1}` | `{a: [{b: 1, c: 2}, {b: 3, c: 4}]}` | `(1, 2) (3, 4)`，同一数组一起展开，不做笛卡尔积 |
| `{a: 1, b: 1}` | `{a: [1], b: [2]}` | **CannotIndexParallelArrays (171)** |

- 一个复合键最多展开一个数组，否则键的数量是各数组长度的乘积。两个字段经过**同一个**数组（比较 `rawdata()` 指针）不算平行。
- 遍历中经过数组的路径分量记入 `MultikeyPaths`，例如 `{"a.b": 1}` 在 `{a: [{b: [1]}]}` 上是 `[{0, 1}]`。索引一旦 multikey 就不会再变回去（与 MongoDB 相同）。Step 11 的规划器需要这个信息来判断能否合并边界。
- **稀疏索引**：所有字段都缺失时不产生键；非稀疏索引则存 null 键，所以唯一索引上第二个缺少该字段的文档会报重复。

### 5. 写路径：要么全部成功，要么什么都不写

```cpp
Collection::insertDocument(doc):
    rid = recordStore->insertRecord(doc)
    status = indexCatalog.indexRecord(doc, rid)   // ① 为所有索引算键并查重  ② 全部写入
    if (!status.isOK()) { recordStore->deleteRecord(rid); return status; }

Collection::updateDocument(rid, newDoc):
    indexCatalog.updateRecord(oldDoc, newDoc, rid)  // 只写变化的键：删 old−new，加 new−old
    recordStore->updateRecord(rid, newDoc)

Collection::deleteDocument(rid):
    indexCatalog.unindexRecord(doc, rid)
    recordStore->deleteRecord(rid)
```

MongoDB 依靠"出错 → 整个 WriteUnitOfWork 回滚"保证一致。mini-mongo 的嵌套 WUOW 在内层失败时不会让外层失败，所以多做一步：`IndexCatalog` **先计算全部键、检查全部唯一约束，然后才写**，失败的插入还会立刻删掉刚插入的记录。即使调用方忽略错误继续 commit，也不会留下没有索引的文档（`testUniqueInsert` 验证了这一点）。

只写变化的键也意味着：更新未被索引的字段时没有任何索引开销；把 `a: [5, 6]` 改成 `a: [6, 7]` 时，6 这个键不会和文档自己冲突。

### 6. 索引的创建与删除

`createIndexes(nss, specs)`：

1. `index_key_validate::validateIndexSpec` 校验并规范化为 `{v: 2, key, name, unique?, sparse?}`；
2. 集合不存在则隐式创建（`createdCollectionAutomatically: true`）；
3. `checkSpecAgainstExisting`：
   - 同名同定义 → 跳过（`note: "all indexes already exist"`）
   - 同名不同键 → `IndexKeySpecsConflict (86)`
   - 同键不同选项，或同键不同名 → `IndexOptionsConflict (85)`
4. `IndexCatalog::createIndex`：新建索引表，扫描已有文档逐个插入键。遇到重复或平行数组就返回错误，WUOW 回滚把索引表和目录项都撤掉。

MongoDB 的索引构建是后台两阶段的：先扫描并外部排序批量灌入，期间的并发写入记在侧表里，最后再追平。等有了并发（Step 15）才有讨论这件事的意义。

`dropIndexes` 接受名字、键模式、`"*"`（除 `_id` 外全部）或名字数组；`_id_` 不能删（`InvalidOptions`）。删除集合会一并删除它的所有索引表。

shell 端模仿 mongosh：`createIndex` 根据键模式生成名字（`{a: 1, "b.c": -1}` → `a_1_b.c_-1`）并打印名字。

### 7. IDHACK

`{_id: <值>}` 是最常见的查询。MongoDB 在规划器之前就识别这种形状，直接在 `_id` 索引上点查：

```
IDHackStage::supportsQuery: 只有一个字段 _id，值不是数组、正则或以 $ 开头的对象
```

`find`、`update`、`delete` 都会用它。`{_id: {$gt: 1}}` 或 `{_id: 1, a: 1}` 仍然走 COLLSCAN，留给 Step 11。

## 文件清单

| 文件 | 内容 |
|------|------|
| `bson/ordering.h` | 键模式各字段的方向位图 |
| `db/storage/key_string.{h,cpp}` | `key_string::Builder`、`encode`、判别字节、RecordId 追加与解析 |
| `db/storage/sorted_data_interface.h` | 索引存储接口与游标 |
| `db/storage/ephemeral/ephemeral_sorted_data_interface.*` | 内存实现 |
| `db/storage/kv/kv_engine.h`、`ephemeral_kv_engine.*` | `createSortedDataInterface` / `getSortedDataInterface` |
| `db/index/btree_key_generator.*` | 文档 → 键，多键路径 |
| `db/index/index_descriptor.*` | 索引定义、默认命名、选项比较 |
| `db/index/index_access_method.*` | 键 → KeyString、查重、DuplicateKey 消息 |
| `db/catalog/index_key_validate.*` | spec 校验 |
| `db/catalog/index_catalog.*` | `IndexCatalogEntry`、`IndexCatalog` |
| `db/catalog/create_indexes.*` | `createIndexes` / `dropIndexes` 命令逻辑 |
| `db/catalog/collection.*`、`create_collection.cpp` | 维护索引；`_id` 索引；删除索引表 |
| `db/exec/idhack.*` | IDHACK 阶段 |
| `shell/shell_session.cpp` | `createIndex(es)`、`getIndexes`、`dropIndex(es)` |
| `tests/test_key_string.cpp` 等 4 个新测试 | 见下 |

## 验证

```bash
cmake --build build -j 8
ctest --test-dir build        # 37 个测试全部通过
./build/mongo --eval "db.c.insertOne({_id: 1})" --eval "db.c.find({_id: 1}).explain()"
```

- `test_key_string`：KeyString 序与 BSON 序两两一致（升/降序）、复合键、字节布局、判别字节与 RecordId。
- `test_sorted_data_interface`：正反向扫描、seek、写入后游标继续、查重、回滚、ident 管理。
- `test_btree_key_generator`：null、稀疏、数组展开、共享数组前缀、平行数组、多键路径。
- `test_index_catalog`：`_id` 索引、spec 校验与冲突、在已有数据上构建、唯一/稀疏、失败不留痕、更新/删除维护索引、删除与回滚、IDHACK。

踩到的坑：`createCollection` 最初先建 `_id` 索引再注册集合。回滚按**逆序**执行，于是先执行"注销集合"（释放了 Collection），再执行"从 IndexCatalog 删除索引项"——访问已释放内存，测试以 `0xc0000374`（堆损坏）退出。改为先注册集合、再建索引后，回滚顺序变成先撤索引、后撤集合。

## 思考题

1. 如果数字直接按 double 的位模式编码，哪些 `long` 值会排错？为什么 `-1e-300` 不能用"floor + 小数部分"的方案？
2. 为什么对象里的字段名前要再写一个"通用类型字节"？去掉它会让哪对对象排错？
3. `{a: 1, b: 1}` 为什么不允许 a、b 都是数组？如果允许，`{a: [1..100], b: [1..100]}` 会产生多少个键？
4. 唯一索引上，两个都没有 `a` 字段的文档为什么会冲突？稀疏索引如何解决？
5. 把 `IndexCatalog::indexRecord` 改成"边算边写"，一个文档在第二个唯一索引上冲突时会留下什么？在 MongoDB 里为什么不会出问题？
6. multikey 标志为什么只增不减？删除所有数组文档后把它清掉会有什么风险？

## 下一步

Step 11：查询规划器。把 MatchExpression 转换成索引边界（`IndexBounds`），生成 IXSCAN + FETCH 计划；多个候选计划用 multi-planner 试跑比较；利用 multikey 信息判断能否合并边界；`explain()` 展示 winningPlan 与 rejectedPlans。
