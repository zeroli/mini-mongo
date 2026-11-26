# Step 11：查询规划器

## 目标

```
test> db.c.createIndex({a: 1})
test> db.c.createIndex({b: 1})
test> db.c.find({a: {$gte: 2}, b: 1}).explain()
{ queryPlanner: { namespace: "test.c", parsedQuery: {...},
    winningPlan: { stage: "FETCH", filter: { b: { $eq: 1 } },
                   inputStage: { stage: "IXSCAN", keyPattern: { a: 1 }, indexName: "a_1",
                                 isMultiKey: false, direction: "forward", indexBounds: { a: [ "[2, inf]" ] } } },
    rejectedPlans: [ { stage: "FETCH", filter: { a: { $gte: 2 } }, inputStage: { stage: "IXSCAN", ... b: [ "[1, 1]" ] } } ] },
  executionStats: { nReturned: 1, executionStages: { ..., keysExamined: 2, docsExamined: 2, ... } } }
test> db.c.find({a: 1}).hint({$natural: 1})      // 强制全表扫描
test> db.c.find({a: 1}).hint('b_1')              // 强制某个索引
```

Step 10 建好了索引，本步让查询真正用上它们：

- 把过滤条件变成**索引边界**（`IndexBounds`），用 IXSCAN + FETCH 代替全表扫描；
- 复合索引、降序索引、多键索引的正确边界；
- 索引顺序能满足 `sort()` 时省掉 SORT 阶段（包括反向扫描）；
- 多个候选计划时，用 **MULTI_PLAN** 让它们"赛跑"，选出最好的；
- `hint()`、`explain()` 的 `winningPlan` / `rejectedPlans`；
- update / delete 也走同一个规划器。

## MongoDB 是怎么做的

| MongoDB | mini-mongo | 简化 |
|---------|-----------|------|
| `db/query/index_bounds.{h,cpp}`（`Interval`、`OrderedIntervalList`） | `db/query/index_bounds.{h,cpp}` | — |
| `db/query/index_bounds_builder.cpp` | `db/query/index_bounds_builder.{h,cpp}` | 只支持 `$eq/$lt/$lte/$gt/$gte/$in`；不支持正则前缀、`$exists`、`$ne`、`$type`、`$elemMatch` |
| `db/query/query_planner.cpp`、`plan_enumerator.cpp`、`planner_access.cpp` | `db/query/query_planner.{h,cpp}` | 只处理顶层 AND；每个候选只用一个索引；没有 `$or` 计划和索引交集 |
| `QuerySolutionNode` 树 + `stage_builder` | 扁平的 `QuerySolution` + `get_executor.cpp` 中的组装 | 计划形状固定 |
| `db/exec/index_scan.cpp` + `IndexBoundsChecker` | `db/exec/index_scan.{h,cpp}` | 后续字段越界时逐个跳过，不做 seek |
| `db/exec/fetch.cpp` | `db/exec/fetch.{h,cpp}` | — |
| `db/exec/multi_plan.cpp`、`db/query/plan_ranker.cpp` | `db/exec/multi_plan.{h,cpp}` | 无 plan cache、无 replanning |
| `PlanExecutor` explain（`explain.cpp`） | `PlanExecutor::explainQueryPlanner()` | 只有 queryPlanner + executionStats |

## 设计

### 1. 从过滤条件到索引边界

`IndexBounds` 为键模式中的每个字段保存一个 **OrderedIntervalList**（有序、互不相交的区间列表）：

```
索引 {a: 1, b: -1}，查询 {a: {$in: [3, 7]}, b: {$gt: 5}}
    a: [ "[3, 3]", "[7, 7]" ]
    b: [ "[inf, 5)" ]          ← 降序字段的区间按索引顺序书写：从大到小
```

`index_bounds_builder::translate()` 把一个叶子谓词变成区间（按值升序）：

| 谓词 | 区间 |
|------|------|
| `{a: 5}` | `[5, 5]` |
| `{a: {$gt: 5}}` | `(5, inf]` |
| `{a: {$lt: "m"}}` | `["", "m")` |
| `{a: {$gt: "m"}}` | `("m", {})` |
| `{a: {$in: [3, 1, "x"]}}` | `[1, 1] [3, 3] ["x", "x"]` |

**类型括号**：在 MongoDB 里，不同类型的值不能比较，`{a: {$gt: 5}}` 不会匹配字符串 `"x"`，尽管在 BSON 顺序里字符串排在数字后面。所以范围谓词的另一端是"同类型的最大/最小值"：数字到 `inf`，字符串到 `{}`（空对象是第一个比所有字符串都大的值，用开区间排除它）。

**精确与不精确（Tightness）**：若区间恰好等于谓词接受的值集合（`kExact`），FETCH 之后就不需要再检查该谓词；否则（`kInexact`）谓词留在 FETCH 的 filter 里。例如 `{a: null}` 也匹配缺少 a 的文档，规划器保守地把它标为不精确。

**同一字段多个谓词取交集**：`{a: {$gt: 2, $lte: 6}}` → `(2, inf] ∩ [-inf, 6] = (2, 6]`。

不能转成边界的谓词（数组相等、正则、`$exists`、`$ne`、`$gt: null` ……）全部作为 FETCH（或 COLLSCAN）的 filter。

### 2. 多键索引的两条限制

**同一字段不能求交集**：

```
文档 {a: [1, 9]}，查询 {a: {$gt: 2, $lt: 6}}
9 > 2 且 1 < 6，所以文档匹配；但没有任何一个键落在 (2, 6) 里。
```

多键字段只用第一个谓词的边界 `(2, inf]`，其余谓词留在 FETCH 里。

**共享数组前缀的字段不能同时加边界**：

```
索引 {"x.a": 1, "x.b": 1}，文档 {x: [{a: 1, b: 2}, {a: 3, b: 4}]}
查询 {"x.a": 1, "x.b": 4} 匹配（不同元素分别满足），但键只有 (1, 2) 和 (3, 4)。
```

规划器用 Step 10 记录的 `MultikeyPaths` 判断：两个字段的公共路径前缀里，如果有某个分量是多键的，后一个字段就只能用 `[MinKey, MaxKey]`。

此外，多键索引上同一文档可能出现多次，IXSCAN 会按 RecordId 去重（explain 中的 `dupsDropped`）。

### 3. IXSCAN

```
对第一个字段的每个区间：
    seek 到区间起点  →  next() … 直到第一个字段越过区间终点
    对每个键：其余字段不在各自区间内则跳过；多键时按 RecordId 去重
    输出 RID_AND_IDX（RecordId + 索引键）
```

起点用 Step 10 的判别字节构造。比如正向扫描、起点包含：

```
KeyString(start, MinKey, MinKey, …, kExclusiveBefore)   ← 排在所有 (start, …) 条目之前
```

起点不包含时，用 `MaxKey` 填充并配 `kExclusiveAfter`，正好跳过所有第一个字段等于 start 的条目。降序字段和反向扫描时，"最小"和"最大"互换。

MongoDB 的 `IndexBoundsChecker` 遇到后续字段越界时会算出下一个可能的键并直接 seek；mini-mongo 逐个跳过，`keysExamined` 会大一些，但结果相同。

`WorkingSetMember` 新增 `RID_AND_IDX` 状态和 `keyData`。**FETCH** 按 RecordId 读文档（文档在此期间被删除则跳过），变成 `RID_AND_OBJ`，再检查剩余谓词。

### 4. 候选计划

`QueryPlanner::plan()` 对每个索引生成一个候选，条件是：

1. 有谓词约束它的**第一个字段**（且该谓词可以转成边界）；或
2. 它能按 `sort()` 要求的顺序返回文档（这时第一个字段用 `[MinKey, MaxKey]`，即"按索引顺序遍历全部文档"）。

没有任何候选时，用 COLLSCAN。

**索引提供排序**：跳过边界是单点的前导字段后，sort 的字段必须依次与键模式字段对应，且方向全部相同（正向扫描）或全部相反（反向扫描）：

```
索引 {a: 1, b: 1}
  {a: 1}  sort {b: -1}      → 反向扫描，无 SORT
  {a: {$in: [1, 2]}} sort {b: 1} → a 不是单点，需要 SORT
```

多键字段不能提供排序（一个文档有多个键）；稀疏索引不能用于全索引扫描或 `{a: null}`（缺少字段的文档不在索引里）。

### 5. MULTI_PLAN：用跑的，不用猜

MongoDB 的规划器**不做代价估算**。它把每个候选都组装成完整的执行树（IXSCAN → FETCH → SORT → SKIP → LIMIT → PROJECTION），放到 `MultiPlanStage` 下面：

```
第一次 work() 时进入试跑：
    轮流对每个候选 work() 一次
    直到某个候选 EOF，或产出 101 个结果，或每个候选都做了 max(10000, 0.3 × 文档数) 次 work
评分：
    score = 1 + advanced / works        生产率
          + 1（若已 EOF）
          + ε（若没有阻塞式 SORT）       ε = min(1/(10·works), 1e-4)，只用于打破平局
胜者继续执行；它在试跑中产出的结果先返回，所以试跑的工作不浪费。
败者只保留下来给 explain 的 rejectedPlans。
```

例子：300 个文档都是 `a: 1`，`b` 各不相同，查询 `{a: 1, b: 7}`：

- `a_1` 计划：每次 work 读一个键、FETCH 一个文档，几乎全被 filter 丢弃，生产率接近 0；
- `b_1` 计划：第 1 次 work 就产出结果，第 2 次 EOF。

`b_1` 胜出，`keysExamined: 2`。

带排序时同理：能提供排序的索引在试跑中就能不断产出结果；需要 SORT 的计划要等子节点读完才产出第一个结果，生产率为 0。

MongoDB 还会把胜出的计划存入 **plan cache**，下次同形状的查询直接使用，并在执行明显变差时重新规划。这里省略了。

### 6. hint 与 IDHACK

- `hint({a: 1})`（按键模式）、`hint('a_1')`（按名字，内部表示为 `{$hint: "a_1"}`）：只为该索引生成计划；第一个字段没有谓词时扫描全部索引。
- `hint({$natural: 1})` / `{$natural: -1}`：正向 / 反向 COLLSCAN。
- 不存在的索引：`BadValue: error processing query: planner returned error :: caused by :: hint provided does not correspond to an existing index`。规划阶段的错误不再被 `runFind` 包上 "Executor error during find command"。
- 带 hint 时不走 IDHACK。`{_id: {$gt: 1}}` 之类的 `_id` 查询现在也通过规划器使用 `_id_` 索引。

### 7. update / delete

`getScanForWrite()` 用同样的规划器为写操作选扫描阶段（不带 sort）。这正是 Step 9 中 `UpdateStage` 记住"已更新的 RecordId"的原因：

```
索引 {a: 1}，updateMany({a: {$gt: 0}}, {$inc: {a: 10}})
文档的键从 1 变成 11，被移到扫描位置的前方；没有这个集合，它会被再次扫描到并再加 10（"万圣节问题"）。
```

### 8. explain

`PlanStage` 现在有两类细节：

- `appendPlanDetails`：计划的形状（filter、排序模式、索引名、边界……），用于 `winningPlan` / `rejectedPlans`；
- `appendStageDetails`：执行统计（`docsExamined`、`keysExamined`、`peakMemoryBytes`……），只出现在 `executionStats`。

`PlanExecutor::explain()` 在 MULTI_PLAN 已决出胜者时直接展示胜者的树。

## 文件清单

| 文件 | 内容 |
|------|------|
| `db/query/index_bounds.{h,cpp}` | `Interval`、`OrderedIntervalList`、`IndexBounds`、区间包含判断 |
| `db/query/index_bounds_builder.{h,cpp}` | 谓词 → 区间、类型括号、交集、按方向对齐 |
| `db/query/query_planner.{h,cpp}` | `QuerySolution`、候选枚举、多键规则、排序提供、hint |
| `db/exec/index_scan.{h,cpp}` | IXSCAN |
| `db/exec/fetch.{h,cpp}` | FETCH |
| `db/exec/multi_plan.{h,cpp}` | MULTI_PLAN 试跑与评分 |
| `db/exec/working_set.h` | `RID_AND_IDX`、`IndexKeyDatum` |
| `db/exec/plan_stage.*` 及各阶段 | `explainPlan` / `appendPlanDetails` |
| `db/query/get_executor.*` | 组装执行树、`getScanForWrite` |
| `db/query/plan_executor.*` | `explainQueryPlanner()` |
| `db/query/find_command.*`、`shell/shell_session.cpp` | `hint`、`.hint()`、新的 explain 输出 |
| `db/ops/write_ops.cpp` | update/delete 使用规划器 |
| `tests/test_index_bounds.cpp`、`tests/test_query_planner.cpp` | 新测试 |

## 验证

```bash
cmake --build build -j 8
ctest --test-dir build        # 39 个测试全部通过
./build/mongo --eval "db.c.insertMany([{_id:1,a:1,b:1},{_id:2,a:2,b:1},{_id:3,a:3,b:2}])" \
              --eval "db.c.createIndex({a:1})" --eval "db.c.createIndex({b:1})" \
              --eval "db.c.find({a: {\$gte: 2}, b: 1}).explain()"
```

- `test_index_bounds`：各种比较的区间、类型括号、`$in` 排序去重、精确性、不可索引的谓词、交集、降序。
- `test_query_planner`：单字段/降序/复合边界、索引提供排序（含反向）、多键不求交集、共享数组前缀、稀疏索引、MULTI_PLAN 选出选择性高的索引、hint，以及**任意计划结果都与 `$natural` 全表扫描一致**的对拍测试、getMore 期间删除索引（`QueryPlanKilled`）、通过索引更新时每个文档只更新一次。

踩到的坑：

- `_id_` 索引能提供 `{_id: ±1}` 排序。Step 8 中依赖 COLLSCAN + SORT 的 explain 测试因此改用 `hint({$natural: 1})` 或按非索引字段排序。这和 MongoDB 的行为一致。
- 构建被中断后留下了一个 0 字节的 `.obj`，链接时报 `undefined reference to vtable`。删掉它重新编译即可。

## 思考题

1. 为什么 `{a: {$gt: 5}}` 的上界是 `inf` 而不是 `MaxKey`？用 `MaxKey` 会出错吗，还是只会变慢？
2. 多键字段上 `{a: {$gt: 2, $lt: 6}}` 只能用一个谓词做边界。如果写成 `{a: {$elemMatch: {$gt: 2, $lt: 6}}}`，为什么就可以求交集？
3. MULTI_PLAN 为什么在某个计划 EOF 时就立即停止试跑？
4. 为什么带阻塞 SORT 的计划在试跑中几乎总是输？什么情况下它反而应该赢？
5. 稀疏索引上 `hint` 一个全索引扫描，MongoDB 会返回不完整的结果。这是 bug 还是特性？
6. 没有 plan cache 时，同一个查询每次都要试跑。plan cache 的键应该包含哪些信息（提示：查询的"形状"而不是具体值）？

## 下一步

Step 12：聚合管道。`$match`、`$project`、`$group`（累加器）、`$sort`、`$limit`、`$skip`、`$unwind`、`$count`；把管道开头的 `$match` / `$sort` 下推给查询层，使其能用上本步的索引计划。
