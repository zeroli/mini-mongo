# Step 9：更新与删除

## 目标

```
test> db.u.updateOne({n: 1}, {$inc: {n: 1}, $push: {tags: 'b'}})
{ acknowledged: true, insertedId: null, matchedCount: 1, modifiedCount: 1, upsertedCount: 0 }
test> db.u.updateOne({_id: 3}, {$set: {x: 1}}, {upsert: true})
{ acknowledged: true, insertedId: 3, matchedCount: 0, modifiedCount: 0, upsertedCount: 1 }
test> db.u.replaceOne({_id: 2}, {only: 'this'})
test> db.u.deleteMany({seen: true})
```

支持的更新操作符：

| 类别 | 操作符 |
|------|--------|
| 字段 | `$set` `$unset` `$inc` `$mul` `$min` `$max` `$rename` `$currentDate` `$setOnInsert` |
| 数组 | `$push`（含 `$each` `$position` `$sort` `$slice`）`$addToSet`（含 `$each`）`$pull` `$pullAll` `$pop` |
| 路径 | 位置操作符 `a.$.b`、全部元素 `a.$[].b`、数组下标 `a.3` |
| 形式 | 操作符更新、替换更新、upsert、`multi` |

不支持：`$[<identifier>]` + `arrayFilters`、`$bit`、聚合管道形式的更新。

## MongoDB 是怎么做的

| MongoDB | mini-mongo | 简化 |
|---------|-----------|------|
| `db/update/update_driver.cpp` | `db/update/update_driver.{h,cpp}` | — |
| `db/update/update_object_node.cpp`、`update_array_node.cpp`、`update_internal_node.cpp` | `db/update/update_node.{h,cpp}`（`UpdateTreeNode` + `UpdateApplier`） | 一个节点类型 |
| `set_node.cpp`、`arithmetic_node.cpp`、`push_node.cpp` 等 20 余个叶子节点 | `db/update/modifier_nodes.{h,cpp}` | 合并到一个文件 |
| `mutablebson::Document`（可原地修改的 BSON） | 无：每次按树重建 BSON | 见下文 |
| `db/update/storage_validation.cpp` | `Collection::updateDocument` 的检查 | 只检查 `_id` 与大小 |
| `db/exec/update_stage.cpp`、`upsert_stage.cpp`、`delete_stage.cpp` | `db/exec/write_stages.{h,cpp}` | upsert 放在 `performUpdate` 中 |
| `db/ops/write_ops_exec.cpp` | `db/ops/write_ops.{h,cpp}` | 单语句 |
| `db/query/query_planner` 中的 `getExecutorUpdate` | 固定计划 `COLLSCAN → UPDATE` | Step 11 换成规划器 |

## 设计

### 1. 更新树

```
{$set: {"a.b": 1, "a.c": 2}, $inc: {d: 1}, $push: {"e.$.f": 3}}

root
├── a
│   ├── b  → SetNode(1)
│   └── c  → SetNode(2)
├── d      → ArithmeticNode(+1)
└── e
    └── $
        └── f → PushNode([3])
```

解析时把每个"操作符 + 路径"插入一棵**按路径分量组织**的树，叶子是具体操作（`ModifierNode`）。插入时检测冲突：

```
{$set: {a: 1, "a.b": 2}}           → ConflictingUpdateOperators (40): Updating the path 'a.b' would create a conflict at 'a'
{$set: {"a.b": 1}, $inc: {a: 1}}   → ... the path 'a' would create a conflict at 'a'
{$set: {a: 1}, $unset: {a: 1}}     → ... the path 'a' ...
```

即一条路径不能等于、包含或被包含于另一条路径，否则结果取决于执行顺序。Step 4 的 `FieldRef` 在这里用来切分路径。

子节点用 `std::map` 存，有序。这决定了**新字段追加的顺序**：`{$set: {b: 1, a: 2}}` 作用于 `{_id: 1}` 得到 `{_id: 1, a: 2, b: 1}`。
MongoDB 5.0 起也是这样（字典序追加），之前的版本则按更新文档中的顺序。

### 2. 应用：边遍历文档边重建

```
applyToObject(obj, node):
    for 文档中每个字段 e（按原顺序）:
        没有对应子节点 → 原样复制
        有子节点       → applyToField(child, e)
    for 子节点中文档里没有的（按字典序）:
        applyToField(child, EOO)            ← 创建新字段

applyToField(node, existing):
    叶子     → modifier.apply(existing) 返回 noop / set(新值) / remove
    existing 缺失 → 子树会创建字段吗？会则建一个空对象递归，否则什么都不做
    existing 是对象 → 递归 applyToObject
    existing 是数组 → applyToArray：子节点名必须是下标、"$" 或 "$[]"
    existing 是标量 → 子树会创建字段则 PathNotViable，否则原样保留
```

MongoDB 用 `mutablebson`（在 BSON 上叠加的可修改树）原地修改，再在必要时序列化。我们**总是重建**整个文档：实现简单、
没有额外的数据结构，代价是每次更新都复制整个文档。由于 WiredTiger 本来就要写入新版本的完整文档，这个代价在 mini 版中可以接受。

**"会创建字段吗"**（`createsMissingField`）是一个关键判断：

| 操作 | 字段缺失时 | 父路径缺失时 |
|------|----------|------------|
| `$set` `$inc` `$push` `$min` ... | 创建 | 创建中间对象 |
| `$unset` `$pull` `$pop` | 什么也不做 | 不创建中间对象 |
| `$setOnInsert` | 只在 upsert 插入时创建 | 同左 |
| `$rename` 目标 | 源字段存在时才创建 | 同左 |

否则 `{$unset: {"x.y": 1}}` 会凭空造出一个 `x: {}`。

**数组路径**：

```
{a: [1, 2]}     $set {"a.1": 9}     → {a: [1, 9]}
{a: [1]}        $set {"a.3": 9}     → {a: [1, null, null, 9]}      用 null 补齐，上限 150 万
{a: [1, 2]}     $unset {"a.0": 1}   → {a: [null, 2]}               不删除，避免后面元素移位
{a: [{b: 1}]}   $set {"a.b": 2}     → PathNotViable: Cannot create field 'b' in element {a: [ { b: 1 } ]}
{}              $set {"a.0": 1}     → {a: {"0": 1}}                不存在时创建的是对象
```

注意与查询的不对称：查询 `{"a.b": 1}` 会隐式遍历数组元素（Step 7），更新 `{$set: {"a.b": 2}}` 却不会——
"更新哪一个元素"必须明确，要么写下标，要么用 `$` / `$[]`。

### 3. 位置操作符 `$` 与 `$[]`

```
db.c.updateOne({grades: 80}, {$set: {"grades.$": 82}})     {grades: [85, 80, 80]} → [85, 82, 80]
db.c.updateOne({"items.sku": "b"}, {$inc: {"items.$.qty": 10}})
db.c.updateMany({}, {$set: {"items.$[].checked": true}})
```

`$` 的值来自查询：Step 7 的 `MatchDetails::elemMatchKey` 记录了"是数组中哪个元素让查询匹配"。
`UpdateStage` 在驱动器需要时（`needsMatchDetails()`）用 `requestElemMatchKey()` 重新匹配一次，把下标传给 `apply()`。
只替换第一个匹配的元素；查询没有涉及数组时报 `The positional operator did not find the match needed from the query.`

`$[]` 对数组的每个元素应用子树；数组不存在时报 `The path 'a' must exist in the document in order to apply array updates.`

### 4. 各操作符的语义细节

| 操作符 | 要点 |
|--------|------|
| `$inc` `$mul` | 缺失字段：`$inc` 设为增量，`$mul` 设为 0（与乘数同类型）。int ⊕ int 溢出升级为 long；long 溢出报错；有 double 参与则为 double。非数值字段报 TypeMismatch，消息里带上文档的 `_id` |
| `$min` `$max` | 用 Step 4 的跨类型比较，所以 `{$min: {a: 1}}` 会把字符串 `"x"` 换成 `1`（数字 < 字符串） |
| `$rename` | 拆成两个叶子：源处删除、目标处写入源的值（从**原文档**读取）。源和目标都不能穿过数组；不能相同、不能互为前缀 |
| `$push` | `$position` 可为负（从末尾数），越界则截断到边界；`$sort` 可以是 `1/-1`（按整个元素）或 `{field: 1}`（按嵌入文档的字段，复用 Step 8 的 `SortPattern`）；顺序是插入 → 排序 → 截取 |
| `$addToSet` | 用 `woCompare` 判断"已存在"，所以 `2.0` 不会被加入 `[1, 2]` |
| `$pull` | 条件是普通对象 `{qty: 0}` → 把元素当文档用查询匹配；条件是操作符 `{$gte: 5}`、正则或标量 → 对每个元素调用 `matchesSingleElement`（Step 7），**不展开**嵌套数组 |
| `$pop` | 1 删最后一个、-1 删第一个；空数组不变 |

没有实际改变的更新不算修改：`UpdateStage` 比较新旧文档的字节，相同就跳过写入，`modifiedCount` 只统计真正的改变。

### 5. 替换更新

```
replaceOne({_id: 1}, {c: 3})   {_id: 1, a: 1, b: 1} → {_id: 1, c: 3}
```

替换文档保留原 `_id` 并放在第一位（Step 6 的 `_id` 查找依赖它是第一个字段）。替换文档给出不同的 `_id` 时，
`Collection::updateDocument` 报 ImmutableField；`{$set: {_id: 2}}` 同样被拒绝，`{$set: {_id: 1}}`（不变）则允许。
顶层出现 `$` 开头字段的替换文档被拒绝（DollarPrefixedFieldName）。替换更新不能 `multi`。

mongosh 在客户端就区分两种形式：`updateOne` 必须带操作符（`Update document requires atomic operators`），
`replaceOne` 不能带操作符（`Replacement document must not contain atomic operators`）。shell 复现了这两个客户端错误。

### 6. Upsert

没有文档匹配且 `upsert: true` 时插入一个新文档：

```
query  {sku: "x", "dims.h": 2, qty: {$gt: 0}}
update {$inc: {qty: 5}, $setOnInsert: {created: true}}

1. 从查询中提取等值条件（顶层和 $and 中的 $eq），得到 {$set: {sku: "x", "dims.h": 2}}
2. 把它作用于 {}               → {dims: {h: 2}, sku: "x"}           （同样是有序追加）
3. 应用 update，isInsert = true → {dims: {h: 2}, sku: "x", created: true, qty: 5}
4. fixDocumentForInsert        → 补 _id 并放在最前（Step 6）
```

第 1、2 步复用了更新机制本身。`$gt`、正则、`$in` 等不是等值的条件被忽略。替换形式的 upsert 只从查询中取 `_id`。
`$setOnInsert` 只在第 3 步生效，所以 `updateOne(..., {$inc: {n: 1}, $setOnInsert: {createdAt: ...}}, {upsert: true})`
可以实现"不存在就创建并初始化，存在就累加"。

### 7. 写阶段与"万圣节问题"

```
COLLSCAN(filter) → UPDATE          COLLSCAN(filter) → DELETE
```

`UpdateStage` / `DeleteStage` 不产出文档，只更新计数。每个文档单独一个 `WriteUnitOfWork`，所以 `updateMany` **不是原子的**：
`testMultiUpdateIsNotAtomic` 中第二个文档的 `$inc` 失败，第一个文档的修改仍然保留，第三个文档没有被处理。MongoDB 的行为相同，
要原子性需要多文档事务。

**万圣节问题**：一个按 `salary` 排序的索引扫描执行 `$inc: {salary: 10}`，更新后的文档在索引中的位置后移，扫描可能再次遇到它，
导致无限加薪。`UpdateStage` 记录已更新的 RecordId 并跳过它们。集合扫描按 RecordId 顺序进行，而更新不改变 RecordId，所以目前不会触发；
Step 10 引入索引扫描后这个保护才真正起作用。

删除阶段一边扫描一边删除：Step 5 的游标每次都用上一条的 RecordId 重新定位，删除当前记录不会影响它。
Step 7 中先收集再删除的 `Helpers::deleteMatching` 因此被删掉了。

### 8. 错误消息

与 MongoDB 的源码和测试逐字对照，例如：

```
Unknown modifier: $foo. Expected a valid update modifier or pipeline-style update specified as an array
Modifiers operate on fields but we found type int instead. For example: {$mod: {<field>: ...}} not {$set: 1}
Cannot create field 'b' in element {a: 5}
Cannot apply $inc to a value of non-numeric type. {_id: 1} has the field 'a' of non-numeric type string
The field 'a' must be an array but is of type int in document {_id: 1}
Cannot have positional (i.e. '$') element in the first component in path '$.a'
```

MongoDB 5.0 起允许空的操作符对象（`{$set: {}}`），这里也一样。

## 文件清单

```
src/mongo/base/error_codes.h                 + PathNotViable(28) ConflictingUpdateOperators(40) EmptyFieldName(56) InvalidOptions(72)
src/mongo/db/update/update_node.{h,cpp}      UpdateTreeNode、冲突检测、UpdateApplier
src/mongo/db/update/modifier_nodes.{h,cpp}   所有叶子操作符
src/mongo/db/update/update_driver.{h,cpp}    解析、替换、upsert 文档
src/mongo/db/exec/write_stages.{h,cpp}       UpdateStage、DeleteStage
src/mongo/db/ops/write_ops.{h,cpp}           performUpdate、performDelete
src/mongo/db/dbhelpers.{h,cpp}               - deleteMatching
src/mongo/shell/shell_session.cpp            updateOne/updateMany/replaceOne，删除走 performDelete
tests/test_update_driver.cpp                 约 90 个用例：每个操作符、位置操作符、错误、替换、upsert 文档
tests/test_write_ops.cpp                     计数、位置更新、替换、upsert、非原子性、删除
```

## 验证

```bash
cmake --build build && ctest --test-dir build --output-on-failure
# 100% tests passed out of 33，零警告
```

## 思考题

1. 为什么 `$unset` 一个数组元素留下 `null` 而不是删除它？如果删除，`{$unset: {"a.0": 1, "a.1": 1}}` 会出什么问题？
2. 查询 `{"a.b": 1}` 会遍历数组，更新 `{$set: {"a.b": 2}}` 却报错。如果让它也遍历数组（更新所有元素），会有什么问题？
3. `$inc` 中 int 溢出升级为 long，long 溢出却报错。为什么不把 long 升级为 double？
4. 两个客户端同时对同一个不存在的文档执行 upsert，可能插入两份吗？什么能阻止它？（提示：`_id` 唯一索引、Step 10）
5. `updateMany` 中途失败后，客户端怎么知道哪些文档已经被修改了？

## 下一步

Step 10：索引——KeyString（把任意 BSON 编码成可以用 `memcmp` 比较的字节串）、`SortedDataInterface`（有序的键 → RecordId 存储）、
`IndexCatalog`、多键索引、唯一索引与 DuplicateKey，以及维护索引与文档一致的写路径。`_id` 的全表扫描查重将被 `_id` 索引取代。
