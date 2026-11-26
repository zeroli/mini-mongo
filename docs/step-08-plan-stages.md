# Step 8：PlanStage 执行引擎与游标

## 目标

把 Step 7 的"全表扫描 + 逐个匹配"拆成可组合的**执行阶段（PlanStage）**，并支持排序、跳过、限制、投影和跨命令的游标：

```
test> db.p.find({age: {$gte: 30}}, {name: 1, age: 1, _id: 0}).sort({age: -1}).limit(2)
{ name: "Cy", age: 40 }
{ name: "Di", age: 35 }
test> db.p.find({city: 'Paris'}).sort({age: 1}).limit(1).explain()
{ namespace: "test.p", parsedQuery: { city: { $eq: "Paris" } }, executionStats: { nReturned: 1,
  executionStages: { stage: "LIMIT", limitAmount: 1, nReturned: 1, works: 7, needTime: 5, isEOF: true,
    inputStage: { stage: "SORT", sortPattern: { age: 1 }, limitAmount: 1, peakMemoryBytes: 127, ...
      inputStage: { stage: "COLLSCAN", filter: { city: { $eq: "Paris" } }, direction: "forward",
                    docsExamined: 4, nReturned: 2, works: 5, needTime: 2, isEOF: true } } } } }
test> db.big.find()        # 每次显示 20 条
...
Type "it" for more
test> it                   # getMore
```

## MongoDB 是怎么做的

| MongoDB | mini-mongo | 简化 |
|---------|-----------|------|
| `db/exec/plan_stage.h`（`work()`、`StageState`、save/restore、detach/reattach） | `db/exec/plan_stage.{h,cpp}` | 统计只有 works/advanced/needTime/isEOF |
| `db/exec/working_set.h`（RID_AND_IDX / RID_AND_OBJ / OWNED_OBJ） | `db/exec/working_set.{h,cpp}` | 暂无 RID_AND_IDX（Step 10） |
| `db/exec/collection_scan.cpp` | 同名 | 无 oplog/clustered 优化 |
| `db/exec/sort.cpp` + `db/sorter/`（可溢出到磁盘的外部排序） | `db/exec/sort.{h,cpp}` | 纯内存，100MB 上限 |
| `db/exec/skip.cpp`、`limit.cpp` | `db/exec/limit_skip.{h,cpp}` | 合并 |
| `db/exec/projection.cpp` + `db/query/projection_parser.cpp`（AST + 投影执行器） | `db/exec/projection.*` + `db/query/projection.*` | 只支持包含/排除 |
| `db/query/sort_pattern.h` + `sort_key_generator` | `db/query/sort_pattern.{h,cpp}` | 多数组字段时逐字段取最值 |
| `db/query/find_command.idl`（IDL 生成） | `db/query/find_command.{h,cpp}` | 手写解析 |
| `db/query/canonical_query.{h,cpp}` | 同名 | — |
| `db/query/get_executor.cpp`（调用查询规划器） | 同名 | 固定计划形状（Step 11 引入规划器） |
| `db/query/plan_executor_impl.cpp` | `db/query/plan_executor.{h,cpp}` | 无 yield 策略、无 stash |
| `db/clientcursor.h`、`db/cursor_manager.cpp`（pin、超时） | `db/cursor_manager.{h,cpp}` | 无 pin、无超时 |
| `db/commands/find_cmd.cpp`、`getmore_cmd.cpp` | `db/query/find.{h,cpp}` | Step 13 再包成命令 |

另一套 SBE（Slot-Based Execution）引擎是 MongoDB 5.0 之后的新执行器；我们实现的是经典引擎。

## 设计

### 1. PlanStage：增量的拉模型

```cpp
enum StageState { ADVANCED, IS_EOF, NEED_TIME, NEED_YIELD };
StageState work(WorkingSetID* out);
```

每次 `work()` 只做**一小份有界的工作**：

- `ADVANCED`：产出一个结果，id 在 `*out`。
- `NEED_TIME`：有进展但还没有结果（如 COLLSCAN 读到一个不匹配的文档、SORT 还在吸收输入）。
- `IS_EOF`：结束。
- `NEED_YIELD`：需要让出锁（Step 15）。

与"火山模型"的 `next()` 一直循环到拿到结果不同，`work()` 从不长时间阻塞。这带来两个能力：

1. **多计划竞赛**（Step 11）：把多个候选计划交替 `work()`，看谁先产出足够多的结果。如果 `next()` 可能在一个计划里卡很久，这就做不到。
2. **让出（yield）**（Step 15）：执行器可以在任意两次 `work()` 之间释放锁，让写操作进来。

代价是每个阶段都要变成显式状态机（SORT 有"吸收中/输出中"两个阶段）。
`explain` 中的计数直接反映了这一点：`COLLSCAN works: 5 = 4 个文档 + 1 次 EOF`，其中 2 个不匹配算 `needTime`；
子阶段的每次 `NEED_TIME` 都会冒泡成父阶段的 `NEED_TIME`，所以 `works` 从下往上累积。

### 2. WorkingSet：在阶段间传 id 而不是文档

```cpp
struct WorkingSetMember { State state; RecordId recordId; BSONObj doc; };
class WorkingSet { WorkingSetID allocate(); WorkingSetMember* get(id); void free(id); };
```

结果在 WorkingSet 里只创建一次，阶段之间传递小整数 id。谁消费掉结果谁负责 `free`（SKIP 跳过的、SORT top-k 淘汰的、执行器返回给调用者的）。
测试中所有计划跑完后都检查 `workingSet.size() == 0`，以发现泄漏。

成员状态：`RID_AND_OBJ`（从集合读出的文档，带 RecordId）、`OWNED_OBJ`（投影等计算出来的文档，不再对应存储记录）。
Step 10 会加入 `RID_AND_IDX`（只有索引键，还没取文档）——"覆盖查询"就是从头到尾都不需要取文档的计划。

用 `std::deque` 存成员，分配新成员时已有成员的指针不失效。

### 3. 各阶段

| 阶段 | 行为 |
|------|------|
| `COLLSCAN` | 每次 `work()` 读一条记录；过滤器内嵌在扫描中（MongoDB 也是如此，没有单独的 FILTER 阶段用于集合扫描） |
| `SORT` | 阻塞：先吸收全部输入（每次 `NEED_TIME`），EOF 后 `stable_sort`，再逐个输出 |
| `SKIP` | 丢弃前 n 个结果 |
| `LIMIT` | 返回 n 个后直接 EOF，**不再向子阶段要数据** |
| `PROJECTION` | 对每个结果应用投影，状态变为 `OWNED_OBJ` |
| `EOF` | 集合不存在时的计划 |

计划形状固定为 `COLLSCAN → SORT → SKIP → LIMIT → PROJECTION`（不需要的阶段省略）。投影放在最后，因为排序可能用到被投影掉的字段。

### 4. 排序

**排序键**：每个排序字段一个值，组成 `{"": v1, "": v2}`，用 Step 4 的 `woCompare(ordering)` 比较，`ordering` 形如 `{"": 1, "": -1}`。

| 字段值 | 升序时的键 | 降序时的键 |
|--------|----------|----------|
| `5` | `5` | `5` |
| 缺失 | `null` | `null` |
| `[3, 1, 2]` | `1`（最小元素） | `3`（最大元素） |
| `[]` | `undefined`（比 null 还小） | `undefined` |

所以一个数组字段在升序和降序中可能处在不同的位置——`testSortMixedTypesAndArrays` 中 `[5, 0]` 升序时按 0 排、降序时按 5 排。
跨类型的顺序直接来自 Step 4 的规范类型顺序（`undefined < null < 数字 < 字符串 < ...`）。

简化：多个排序字段都穿过同一个数组时（`{"a.x": 1, "a.y": 1}`），MongoDB 会在数组元素间选出整体最优的键组合，我们逐字段独立取最值。

**top-k**：有 `limit` 时只需保留前 `skip + limit` 个。缓冲达到 2k 时排序并截断，被淘汰的 WorkingSet 成员立即释放。
内存从 O(n) 降到 O(k)，时间是 O(n log k) 的摊还形式。

**内存上限**：缓冲的文档 + 键超过 100MB 时报 `QueryExceededMemoryLimitNoDiskUseAllowed (292)`，消息与 MongoDB 相同。
MongoDB 在 `allowDiskUse: true` 时会把有序的块写到临时文件再多路归并（`db/sorter/`）；我们没有实现外部排序。
这就是为什么生产环境的排序查询需要能提供顺序的索引——Step 11 会让规划器利用索引顺序来避免 SORT 阶段。

### 5. 投影

```
{name: 1, "address.city": 1}         包含：只保留这些（加 _id）
{password: 0, "address.zip": 0}      排除：去掉这些
{name: 1, _id: 0}                    _id 是唯一可以在包含投影中排除的字段
```

解析成字段树（`address → {city}`），应用时按**文档的字段顺序**遍历：

- 遇到叶子：包含 → 保留，排除 → 丢弃。
- 遇到中间节点：对象则递归；数组则对每个元素递归（对象元素递归、嵌套数组递归、标量在包含模式下丢弃、排除模式下保留）。

错误与 MongoDB 相同：`{a: 1, b: 0}` → 31254；`{a: 1, "a.b": 1}` → 31249 路径冲突。`$slice`、`$elemMatch`、位置投影 `a.$`、计算字段返回 `NotImplemented`。

### 6. FindCommandRequest 与 CanonicalQuery

```
{find: "users", filter, projection, sort, skip, limit, batchSize, singleBatch}
        │  FindCommandRequest::parse   字段类型、未知字段（40415）、范围（51024）
        ▼
FindCommandRequest
        │  CanonicalQuery::canonicalize  解析过滤器 / 投影 / 排序
        ▼
CanonicalQuery  →  getExecutorFind  →  PlanExecutor
```

规划器（Step 11）只看 `CanonicalQuery`，所有输入错误在此之前已经报告。`limit: 0` 表示无限制。

### 7. PlanExecutor

```cpp
ExecState getNext(BSONObj* out);   // 循环调用 root->work()，吸收 NEED_TIME
void saveState(); void restoreState();
void detachFromOperationContext(); void reattachToOperationContext(opCtx);
```

执行器拥有计划需要的一切：阶段树、WorkingSet，以及 CanonicalQuery（阶段中的过滤器指针指向它）。

### 8. 游标与 getMore

```
find（第一批，默认 101 条）
  ├─ 结果取完了 → cursorId = 0
  └─ 还有剩余 → saveState() → detach → 存入 CursorManager，返回随机的 64 位 cursorId
getMore(cursorId, batchSize)
  ├─ 找不到 → CursorNotFound (43)
  ├─ 命名空间不符 → Unauthorized (13)，游标保留
  ├─ reattach → restoreState()（集合被删 → QueryPlanKilled，游标关闭）
  ├─ 取一批（batchSize 条或约 16MB）
  └─ 取完 → 删除游标，返回 cursorId = 0；否则 saveState → detach
```

- **随机 cursorId**：防止一个客户端猜到别人的游标号去读取数据。
- **一个游标跨越多个操作**：每个 getMore 带来新的 `OperationContext`，所以阶段要能 detach / reattach。
- **集合被删除后再重建**：Step 5 的游标能在增删记录后继续，但集合本身没了就不行。`CollectionScan::restoreState` 按名字重新查找集合并比较
  **uuid**——每个 `Collection` 实例都有一个唯一 id（对应 MongoDB 的集合 UUID）。只比较指针不够：被删除的 Collection 释放后，
  新建的同名集合可能恰好分配在同一地址（ABA 问题）。`testRestoreAfterDropKillsPlan` 就是删除后立刻重建同名集合。
- **恰好取完的批次**：最后一批恰好等于 batchSize 时，计划还不知道自己结束了（集合扫描要再读一次才发现 EOF），
  所以会返回一个非零 cursorId，下一次 getMore 返回空批次。MongoDB 也是这样。
- 在游标存活期间追加的文档会被后续 getMore 看到（集合扫描按 RecordId 继续），这不是快照读。
- 回复格式：`{cursor: {firstBatch|nextBatch: [...], id, ns}, ok: 1}`，Step 13 的命令层直接使用。

### 9. Shell

- 语句解析升级为**调用链**：`db.n.find(...).sort(...).skip(...).limit(...)`，匹配括号时跳过字符串字面量里的括号。
- 每页 20 条，还有剩余时显示 `Type "it" for more`；`it` 执行 getMore；新的 find 会 kill 上一个游标。
- `limit(-n)`：像 mongosh 一样表示"n 条，单批次"。
- `.explain()` 执行计划并输出各阶段统计。

### 10. 测试宏的一个修复

`CHECK_EQ(parseError(...).reason(), ...)` 触发了 `-Wdangling-reference`：宏用 `const auto&` 绑定了 `reason()` 返回的引用，
而 `Status` 临时对象在那条语句结束时就销毁了。宏现在**拷贝**两个操作数。这是本项目第四次遇到"引用比对象活得久"。

## 文件清单

```
src/mongo/db/exec/working_set.{h,cpp}
src/mongo/db/exec/plan_stage.{h,cpp}           PlanStage、EOFStage、explain
src/mongo/db/exec/collection_scan.{h,cpp}
src/mongo/db/exec/sort.{h,cpp}                 top-k、内存上限
src/mongo/db/exec/limit_skip.{h,cpp}
src/mongo/db/exec/projection.{h,cpp}
src/mongo/db/query/sort_pattern.{h,cpp}
src/mongo/db/query/projection.{h,cpp}
src/mongo/db/query/find_command.{h,cpp}
src/mongo/db/query/canonical_query.{h,cpp}
src/mongo/db/query/get_executor.{h,cpp}
src/mongo/db/query/plan_executor.{h,cpp}
src/mongo/db/query/find.{h,cpp}                runFind / runGetMore / killCursor
src/mongo/db/cursor_manager.{h,cpp}
src/mongo/db/catalog/collection.{h,cpp}        + uuid
src/mongo/db/service_context.h                 + CursorManager
src/mongo/db/dbhelpers.cpp                     find 改用 PlanExecutor
src/mongo/shell/shell_session.{h,cpp}          调用链、it、explain
tests/test_projection.cpp
tests/test_query_parsing.cpp                   SortPattern、FindCommandRequest、CanonicalQuery
tests/test_plan_stages.cpp                     阶段状态、排序语义、top-k、内存上限、explain、删除后恢复
tests/test_find_cursor.cpp                     批次、游标生命周期、getMore 错误
```

## 验证

```bash
cmake --build build && ctest --test-dir build --output-on-failure
# 100% tests passed out of 31，零警告
```

## 思考题

1. 如果 `CollectionScan` 在一次 `work()` 中一直读到匹配的文档才返回，对一个只有 0.1% 文档匹配的查询，多计划竞赛会出什么问题？
2. 为什么 SORT 后面的 LIMIT 不能省掉，即使 SORT 已经做了 top-k？（提示：SKIP）
3. 投影为什么放在 SORT 之后？什么情况下可以把它提前？
4. 一个 getMore 之间文档被更新、位置移动（比如更新后变大），集合扫描会不会把它返回两次？WiredTiger 中 RecordId 会因更新改变吗？
5. 游标 id 是 64 位随机数。如果改成自增整数，会有什么安全问题？

## 下一步

Step 9：更新与删除——`$set/$unset/$inc/$mul/$min/$max/$rename/$push/$pull/$addToSet/$pop`、替换更新、upsert、
`multi`、位置操作符 `$`（用 Step 7 的 elemMatchKey），以及 `updateOne/updateMany/replaceOne/deleteOne/deleteMany`。
