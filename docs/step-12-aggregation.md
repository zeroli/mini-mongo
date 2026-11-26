# Step 12：聚合管道

## 目标

```
test> db.o.insertMany([{item: 'a', qty: 2}, {item: 'b', qty: 5}, {item: 'a', qty: 7}])
test> db.o.aggregate([{$group: {_id: '$item', total: {$sum: '$qty'}}}, {$sort: {total: -1}}])
{ _id: "a", total: 9 }
{ _id: "b", total: 5 }
test> db.o.countDocuments({item: 'a'})          // 内部就是一条聚合
2
test> db.o.aggregate([{$match: {qty: {$gt: 1}}}, {$count: 'n'}], {explain: true})
{ stages: [ { $cursor: { queryPlanner: { ..., winningPlan: {...} } } },
            { $group: { _id: null, n: { $sum: 1 } } }, { $project: { _id: 0 } } ], ok: 1 }
```

支持的内容：

| 类别 | 内容 |
|------|------|
| 阶段 | `$match` `$project` `$addFields`/`$set` `$unset` `$group` `$sort` `$limit` `$skip` `$unwind` `$count` `$replaceRoot`/`$replaceWith` |
| 表达式 | 字段路径 `"$a.b"`、`$$ROOT`/`$$CURRENT`/`$$REMOVE`、对象与数组表达式、`$literal` |
| 运算符 | `$add $subtract $multiply $divide $mod $abs` `$concat $toUpper $toLower` `$eq $ne $gt $gte $lt $lte $cmp` `$and $or $not $cond $ifNull` `$size $arrayElemAt $in` |
| 累加器 | `$sum $avg $min $max $first $last $push $addToSet $count` |
| 优化 | `$match` 合并、`$sort`/`$match` 交换、`$skip`/`$limit` 交换、`$sort`+`$limit` 合并为 top-k，以及把开头的 `$match`/`$sort`/`$limit` **下推**为 find，从而用上 Step 11 的索引计划 |

不支持：`$lookup`、`$facet`、`$bucket`、`$let`/`$map`/`$filter` 等带变量的表达式、日期运算符、`$out`/`$merge`、溢出到磁盘（`allowDiskUse`）、游标分批（结果一次全部返回）。

## MongoDB 是怎么做的

| MongoDB | mini-mongo | 简化 |
|---------|-----------|------|
| `db/exec/document_value/value.h`、`document.h` | `db/pipeline/value.{h,cpp}` | 用单元素 BSONObj 表示值，没有可变的 `Document` |
| `db/pipeline/expression.cpp`（上百个运算符） | `db/pipeline/expression.{h,cpp}` | 24 个运算符，只有 ROOT/CURRENT/REMOVE 变量 |
| `db/pipeline/accumulator_*.cpp` | `db/pipeline/accumulator.{h,cpp}` | — |
| `db/exec/inclusion_projection_executor.cpp`、`exclusion_projection_executor.cpp`、`add_fields_projection_executor.cpp` | `db/pipeline/projection_executor.{h,cpp}` | 一个类三种模式 |
| `db/pipeline/document_source_*.cpp` | `db/pipeline/document_source.{h,cpp}` | 全部阶段在一个文件；`$group` 不溢出到磁盘 |
| `db/pipeline/pipeline.cpp`（`optimizePipeline`）+ 各阶段的 `doOptimizeAt` | `db/pipeline/pipeline.{h,cpp}` 的 `optimizeAt` | 只实现五条规则 |
| `db/pipeline/pipeline_d.cpp`（`PipelineD::prepareCursorSource`） | `Pipeline::attachCursor` | 只下推开头的 `$match`/`$sort`/`$limit`，不做投影下推 |
| `commands/run_aggregate.cpp` | `runAggregate` / `explainAggregate` | 返回全部结果，不建游标 |

## 设计

### 1. Value：表达式里流动的值

聚合表达式需要表示"任何 BSON 值"，还要表示**缺失（missing）**——字段不存在，和 `null` 不同：

```
{$project: {x: "$nope"}}          → 输出里没有 x（缺失）
{$project: {x: {$ifNull: ["$nope", null]}}} → x: null
```

MongoDB 有专门的 `Value`/`Document` 类（可变、写时复制）。mini-mongo 的 `Value` 只是一个单元素 BSONObj `{"": v}` 加一个指向它的 `BSONElement`，EOO 表示缺失。复制 `Value` 只增加共享缓冲区的引用计数。

`Value::compare` 就是 BSON 比较（`1 == 1.0`），缺失排在最前。`$group` 的键、`$addToSet`、`$min/$max`、`$eq` 等都用它。

### 2. 表达式

`Expression::parseOperand(element)` 按值的形状分派：

| 形状 | 解析结果 |
|------|----------|
| `"$a.b"` | `ExpressionFieldPath` |
| `"$$ROOT.a"`、`"$$REMOVE"` | 变量（同一个类） |
| `{$add: [...]}`（唯一字段，以 `$` 开头） | 运算符 |
| `{total: "$a", k: 1}` | 对象表达式 |
| `["$a", 2]` | 数组表达式 |
| 其他 | 常量 |

**字段路径遇到数组**会对每个元素继续求值并收集结果：

```
{items: [{price: 1}, {price: 3}, 7]}
"$items.price" → [1, 3]          （7 不是对象，不贡献值）
```

这和查询（Step 7）的隐式数组遍历是两套规则：查询问"有没有某个元素满足"，表达式要的是一个具体的值。

**运算符**由一张表驱动：`名字 → {求值函数, 最少参数, 最多参数}`。参数可以写成数组，也可以是单个值（`{$size: "$arr"}`）。参数个数不对时报 `16020: Expression $subtract takes exactly 2 arguments. 1 were passed in.`。

**数值类型**：`$add`、`$multiply`、`$sum` 共用 `NumericFold`。全是 int 且不溢出时结果为 int，有 long 时为 long，有 double 或 long 溢出时为 double：

```
{$add: [2147483647, 1]}     → 2147483648（NumberLong）
{$multiply: [5, 2.5, 2]}    → 25.0
{$add: [<date>, 500]}       → 日期 + 500 毫秒
```

大多数运算符遇到 `null`/缺失返回 `null`（`$add`、`$concat` 等）。错误码和消息取自 MongoDB，例如 `16554: $add only supports numeric or date types, not string`。

### 3. 投影执行器：$project / $addFields / $unset

三者都是"按路径树改写文档"，共用 `ProjectionExecutor`：

```
{$project: {a: 1, "b.c": 1, total: {$add: ["$x", "$y"]}}}

root
├── _id   include      （包含式投影默认保留 _id）
├── a     include
├── b
│   └── c include
└── total computed
```

| 模式 | 规则 |
|------|------|
| 包含 | 按输入文档的字段顺序保留命中的字段；计算字段按 spec 顺序追加在后面；数组中的非对象元素被丢弃 |
| 排除 | 复制文档，跳过命中的叶子；数组中的标量保留 |
| addFields | 保留所有字段；已存在的字段**原地**替换，新字段追加；值总是表达式，所以 `{a: 1}` 是把 a 设为 1；求值为缺失（`$$REMOVE`）会删除字段 |

`{a: {b: 1}}` 与 `{"a.b": 1}` 等价；`{a: 1, "a.b": 1}` 报 `31250 Path collision`；包含和排除混用报 `31254`（`_id` 例外）。`$unset: ["a", "b.c"]` 就是一个排除式投影。

### 4. 阶段：拉取模型

```cpp
class DocumentSource {
    virtual std::optional<BSONObj> getNext() = 0;   // 从 source_ 拉取
    virtual BSONObj serialize() const = 0;          // explain
};
```

和 Step 8 的 PlanStage 相比，没有 `NEED_TIME`：`getNext()` 一直拉到有结果或输入耗尽为止。聚合阶段不需要和别的计划交错执行（MULTI_PLAN 只发生在下推后的 `$cursor` 里面）。

| 阶段 | 实现要点 |
|------|----------|
| `$group` | 第一次 `getNext()` 时读完全部输入；`std::map<Value, 下标>` 找组，键缺失视为 null；按"首个文档到达的顺序"输出组 |
| `$sort` | 读完输入后稳定排序，键用 Step 8 的 `SortPattern::computeSortKey`；有 limit 时只保留前 k 个；超过 100MB 报 292 |
| `$unwind` | 数组的每个元素输出一份文档（字段原地替换）；`includeArrayIndex` 写入 NumberLong 下标；`preserveNullAndEmptyArrays` 保留 null/缺失/空数组（空数组会删掉该字段）；非数组值原样输出 |
| `$count: "n"` | 解析时展开为 `$group: {_id: null, n: {$sum: 1}}` + `$project: {_id: 0}`，与 MongoDB 相同。没有输入时没有输出 |
| `$replaceRoot` | 新根必须是对象，否则 40228 |

### 5. 管道优化

`Pipeline::optimize()` 反复扫描相邻阶段，直到没有规则可用：

```
$match A, $match B      → $match {$and: [A, B]}
$sort, $match           → $match, $sort          先过滤，少排序
$skip n, $limit m       → $limit n+m, $skip n    让 limit 能碰到前面的 $sort
$sort, $limit m         → $sort(top m)
$limit a, $limit b      → $limit min(a, b)
$skip a, $skip b        → $skip a+b
```

一个小陷阱：带 limit 的 `$sort` 后面的 `$match` **不能**前移——top-k 决定了哪些文档留下，先过滤会改变结果。测试 `[$sort qty:-1, $limit 2, $match qty<10]` 验证了这一点。

`$sort, $skip 1, $limit 2` 经过两步变成 `$sort(top 3), $skip 1`。

### 6. 下推：让聚合用上索引

`Pipeline::attachCursor()` 把开头的 `$match`、紧跟的 `$sort`（及其 limit）或 `$limit` 取出来，组成一个 `FindCommandRequest`，交给 Step 11 的 `getExecutorFind`，然后在管道最前面放一个 `$cursor` 阶段：

```
[$sort {qty: 1}, $match {qty: {$gt: 1}}, $project {qty: 1}]
   ↓ optimize                 [$match, $sort, $project]
   ↓ attachCursor             [$cursor(find filter=…, sort=…), $project]
```

有 `{qty: 1}` 索引时，`$cursor` 的 winningPlan 就是 IXSCAN，`$sort` 也由索引提供。`explain: true` 时输出 `{stages: [...]}`，第一项是 `$cursor` 的 queryPlanner。

MongoDB 的 `PipelineD` 还会做依赖分析：如果后续阶段只用到 `item` 和 `qty`，就把一个投影也下推，甚至做覆盖查询。这里省略了。

### 7. shell

- `db.c.aggregate(pipeline)` 打印全部结果，`db.c.aggregate(pipeline, {explain: true})` 打印 explain。
- `countDocuments(filter)` 改成 mongosh 的做法：执行 `[{$match: filter}, {$group: {_id: 1, n: {$sum: 1}}}]`，没有结果时返回 0。

## 文件清单

| 文件 | 内容 |
|------|------|
| `db/pipeline/value.{h,cpp}` | `Value`、`ValueLess`、`NumericFold` |
| `db/pipeline/expression.{h,cpp}` | 表达式解析与运算符表 |
| `db/pipeline/accumulator.{h,cpp}` | 累加器 |
| `db/pipeline/projection_executor.{h,cpp}` | `$project` / `$addFields` / `$unset` |
| `db/pipeline/document_source.{h,cpp}` | 阶段解析与实现 |
| `db/pipeline/pipeline.{h,cpp}` | 解析、优化、下推、`runAggregate`、`explainAggregate` |
| `base/error_codes.h` | `InvalidPipelineOperator (168)` |
| `shell/shell_session.cpp` | `aggregate`、新的 `countDocuments` |
| `tests/test_expression.cpp`、`tests/test_pipeline.cpp` | 新测试 |

## 验证

```bash
cmake --build build -j 8
ctest --test-dir build        # 41 个测试全部通过
./build/mongo --eval "db.o.insertMany([{item:'a',qty:2},{item:'b',qty:5},{item:'a',qty:7}])" \
              --eval "db.o.aggregate([{\$group: {_id: '\$item', total: {\$sum: '\$qty'}}}])"
```

- `test_expression`：字段路径与数组、变量、常量/对象/数组表达式、算术类型提升与溢出、日期加法、字符串、比较与逻辑、`$cond` 两种写法、数组运算符、各类错误码；三种投影模式与路径冲突。
- `test_pipeline`：各阶段的结果、`$group` 的累加器与复合键、`$unwind` 的选项、`$count`、`$replaceRoot`、阶段解析错误、优化规则（通过 explain 观察阶段列表）、带 limit 的 `$sort` 不与 `$match` 交换、下推后使用索引、集合不存在。

## 思考题

1. 为什么 `"$items.price"` 在表达式里返回数组 `[1, 3]`，而查询 `{"items.price": 1}` 只是问"有没有"？试着给出一个两者结果不一致的文档。
2. `$group` 在第一次 `getNext()` 时就读完全部输入。哪些阶段必须这样"阻塞"？`$match`、`$project`、`$unwind` 为什么不需要？
3. 规则 `$skip n, $limit m → $limit n+m, $skip n` 为什么是等价的？它有什么好处？
4. 如果把 `$project` 放在 `$match` 前面，下推还能发生吗？MongoDB 会怎样处理 `[$project {a: 1}, $match {a: 5}]`？
5. `countDocuments` 为什么不直接用集合的记录数（`numRecords`）？什么时候可以用（提示：`estimatedDocumentCount`）？
6. `$addToSet` 的输出顺序在 MongoDB 中是不确定的。这里用了"首次出现顺序"，这种确定性可能让用户依赖上不该依赖的行为吗？

## 下一步

Step 13：命令层。`Command` 注册表与 `OpMsgRequest`，把 `find/getMore/insert/update/delete/aggregate/createIndexes/drop/listCollections/listIndexes` 都变成接收 BSON 命令、返回 BSON 回复的命令；shell 改为构造命令文档来调用它们，为 Step 14 的网络协议做准备。
