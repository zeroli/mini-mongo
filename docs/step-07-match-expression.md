# Step 7：查询过滤 MatchExpression

## 目标

把 `{age: {$gte: 21}, tags: "vip", $or: [...]}` 这样的过滤条件解析成一棵表达式树，并判断文档是否匹配。

```
shop> db.p.find({age: {$gt: 30}})
{ _id: 1, name: "Ann", age: 31, tags: [ "a", "b" ] }
{ _id: 3, name: "Cy", age: 40 }
shop> db.p.countDocuments({$or: [{name: /^a/i}, {age: {$lt: 30}}]})
2
shop> db.p.deleteMany({age: {$gte: 30}})
{ acknowledged: true, deletedCount: 2 }
```

支持的操作符：

| 类别 | 操作符 |
|------|--------|
| 比较 | `$eq` `$ne` `$gt` `$gte` `$lt` `$lte` `$in` `$nin` |
| 元素 | `$exists` `$type` |
| 求值 | `$regex`（含 `/re/flags` 字面量）、`$mod` |
| 数组 | `$all` `$elemMatch` `$size` |
| 逻辑 | `$and` `$or` `$nor` `$not`、`$alwaysTrue` `$alwaysFalse`、`$comment` |

不支持：`$expr`、`$where`、`$text`、`$jsonSchema`、地理和位运算操作符，以及 collation。

## MongoDB 是怎么做的

| MongoDB | mini-mongo |
|---------|-----------|
| `db/matcher/expression.h`（`MatchExpression` 基类，30+ 种 MatchType） | `db/matcher/expression.{h,cpp}`（基类 + 逻辑节点） |
| `db/matcher/expression_leaf.{h,cpp}` | 同名：比较、正则、$mod、$exists、$in |
| `db/matcher/expression_type.h` | 合并进 `expression_leaf` |
| `db/matcher/expression_array.{h,cpp}` | 同名：$elemMatch、$size |
| `db/matcher/expression_tree.{h,cpp}` | 合并进 `expression.cpp` |
| `db/matcher/expression_parser.{h,cpp}`（按操作符名分发到解析函数表） | 同名：一个 `Parser` 类 |
| `db/matcher/path.{h,cpp}`（`ElementPath`、`BSONElementIterator` 状态机） | `db/matcher/path.{h,cpp}`：递归的 `traversePath` |
| `db/matcher/match_details.h` | 同名 |
| PCRE2 正则 | `std::regex`（ECMAScript），只支持 `i`、`m` |

## 设计

### 1. 表达式树

```
{age: {$gte: 21, $lt: 65}, $or: [{tags: "vip"}, {score: {$gt: 90}}]}

AND
├── GTE  age 21
├── LT   age 65
└── OR
    ├── EQ  tags  "vip"
    └── GT  score 90
```

```cpp
class MatchExpression {
    virtual bool matchesBSON(const BSONObj& doc, MatchDetails* = nullptr) const;
    virtual bool matchesSingleElement(const BSONElement& e, MatchDetails* = nullptr) const;
    virtual void serialize(BSONObjBuilder&) const;
};
```

- **叶子**（`PathMatchExpression` 子类）：路径 + 对单个值的判断。`matchesBSON` 遍历路径能到达的**所有值**，任一满足即匹配。
- **内部节点**：`$and` / `$or` / `$nor` / `$not`。
- `matchesSingleElement`：只判断一个值，不管路径。`$elemMatch: {$gt: 80, $lt: 90}` 用它对每个数组元素求值。

同一层的多个字段、同一个字段的多个操作符都隐式 AND；只有一个子节点时 AND 被折叠成那个子节点。

**规范化序列化**：`toString()` 输出统一形式，便于调试和测试，也是 Step 11 计划缓存（相同"形状"的查询共享计划）的基础：

| 输入 | 规范形式 |
|------|---------|
| `{a: 1}` | `{ a: { $eq: 1 } }` |
| `{a: {$ne: 1}}` | `{ a: { $not: { $eq: 1 } } }` |
| `{a: {$exists: false}}` | `{ a: { $not: { $exists: true } } }` |
| `{a: {$all: [1, 2]}}` | `{ $and: [ { a: { $eq: 1 } }, { a: { $eq: 2 } } ] }` |
| `{}` | `{}` |

### 2. 核心难点：路径遍历语义

一个叶子到底比较哪些值？这由 `traversePath` 决定（对应 MongoDB 的 `BSONElementIterator`，原实现是一个 300 多行的状态机，我们写成递归）：

| 文档 | 路径 | 访问到的值（`值@数组下标`） |
|------|------|-------------------------|
| `{a: 1}` | `a` | `1@` |
| `{}` | `a` | `missing@` |
| `{a: 5}` | `a.b` | `missing@`（标量没有子字段） |
| `{a: [1, 2]}` | `a` | `1@0` `2@1` `[1, 2]@` ← **元素 + 数组本身** |
| `{a: [{b: 1}, {b: 2}, {c: 3}]}` | `a.b` | `1@0` `2@1` `missing@2` |
| `{a: [{b: [1, 2]}]}` | `a.b` | `1@0` `2@0` `[1, 2]@0` |
| `{a: [[{b: 1}]]}` | `a.b` | （无）嵌套数组不展开 |
| `{a: [4, 5]}` | `a.1` | `5@`（数字部分作为下标） |
| `{a: [{"0": 7}]}` | `a.0` | `7@0` `{0: 7}@`（字段名 "0" 和下标 0 都试） |
| `{a: []}` | `a.b` | （无） |

由此推出 MongoDB 那些"出人意料"的行为：

```
{a: 1}            匹配 {a: [1, 2]}          数组元素被逐个比较
{a: [1, 2]}       匹配 {a: [[1, 2], 3]}     元素 [1, 2] 等于查询值
{a: null}         匹配 {} 和 {a: [null]}    缺失被访问为 EOO，EOO 等于 null
{"a.b": null}     匹配 {a: 5}               标量中间路径 = 缺失
{"a.b": null}     不匹配 {a: []}            空数组中间路径什么都不产生
{a: {$gt: 2, $lt: 4}}  匹配 {a: [1, 5]}    5 满足 $gt，1 满足 $lt —— 不同元素！
```

最后一个是 MongoDB 最常见的"坑"：多个条件可以被**不同的**数组元素满足。要求**同一个**元素满足所有条件，必须用 `$elemMatch`：

```
{a: {$elemMatch: {$gt: 2, $lt: 4}}}   不匹配 {a: [1, 5]}，匹配 {a: [1, 3]}
{a: {$elemMatch: {b: 1, c: 2}}}       不匹配 {a: [{b: 1}, {c: 2}]}
{"a.b": 1, "a.c": 2}                  匹配   {a: [{b: 1}, {c: 2}]}
```

数组操作符（`$size`、`$elemMatch`）不展开末尾数组（`traverseLeafArray = false`），只看数组本身。

### 3. 比较语义（与 MongoDB 的 `ComparisonMatchExpression` 逐行对应）

```
类型不同时:
    规范类型不同:
        缺失/undefined (0) 与 null (5)  → 视为相等（$eq / $lte / $gte 为真）
        右侧是 MaxKey                    → $lt / $lte 为真
        右侧是 MinKey                    → $gt / $gte 为真
        否则                              → false        ← "类型括号"
非 $eq 且任一侧是 NaN                     → 只有 NaN $lte/$gte NaN 为真
否则 compareElements（Step 4）
```

**类型括号（type bracketing）**：`{age: {$gt: 5}}` 不会匹配 `{age: "six"}`，尽管按 Step 4 的规范顺序字符串大于所有数字。
比较操作符只在同一规范类型内比较——这符合直觉，也让索引范围扫描（Step 11）只需扫描一个类型的区间。

### 4. 否定操作符作用于整条路径

`$ne`、`$nin`、`$not`、`{$exists: false}` 都被解析为 `NOT(正向叶子)`，**在整条路径上取反**，而不是对每个元素取反：

```
{a: {$ne: 1}}  不匹配 {a: [1, 2]}   因为 {a: 1} 匹配它（元素 1）
{a: {$ne: 1}}  匹配   {}            因为 {a: 1} 不匹配缺失字段
{a: {$not: {$gt: 5}}}  匹配 {a: "x"}   类型括号使 $gt 为假，取反为真
```

### 5. 其他操作符

- **`$in`**：值列表里可以混合正则（`{$in: [/^ab/, 3]}`）。`null` 在列表中时匹配缺失字段。
- **`$all`**：`{$all: [1, 2]}` ≡ `{$and: [{a: 1}, {a: 2}]}`；`$all: []` 不匹配任何东西；
  也支持 `{$all: [{$elemMatch: ...}, ...]}`。
- **`$elemMatch` 的两种形式**：第一个键是操作符（且不是 `$and/$or/$nor`）时为**值形式**，逐元素调用 `matchesSingleElement`；
  否则为**对象形式**，把每个对象元素当作文档用子过滤器匹配。
- **`$type`**：数字代码或别名（`"string"`、`"objectId"`…），`"number"` 表示所有数值类型；也可以是数组。
- **`$regex`**：只匹配字符串（和 Symbol）；对存储的正则值，要求模式与选项完全相同。
  MongoDB 用 PCRE2，我们用 `std::regex`，它没有 `x`（忽略空白）和 `s`（dotall）模式，遇到会报错而不是悄悄忽略。
- **`$mod`**：`[除数, 余数]`，double 先截断，NaN/Inf 不匹配，除数为 0 报错。

### 6. MatchDetails 与 elemMatchKey

```
{grades: {$gt: 90}}  匹配  {grades: [80, 95]}  →  elemMatchKey = "1"
```

`traversePath` 在每个值旁边带上"最外层被隐式遍历的数组下标"，叶子匹配成功时写入 `MatchDetails`。
Step 9 的位置更新操作符 `$set: {"grades.$": 100}` 用它定位要修改的元素。
`$or` / `$nor` / `$not` 不报告下标——匹配的是哪个分支有歧义。

### 7. 解析器

```
parseFilter(obj):                      顶层、$and/$or/$nor 的子句、对象形式 $elemMatch 的内部
    $and/$or/$nor/$comment/$alwaysTrue/$alwaysFalse → 逻辑节点
    其他 $xxx                          → "unknown top level operator"
    field: {$op: ..., ...}            → 每个操作符一个叶子（第一个键以 $ 开头才算操作符对象）
    field: /regex/                     → 正则叶子
    field: value                       → $eq 叶子（对象值表示整体相等）
```

- `{a: {$gt: 1, b: 2}}` → `unknown operator: b`；`{a: {b: 2, $gt: 1}}` → 对 `{b: 2, $gt: 1}` 整体相等（与 MongoDB 一致：只看第一个键）。
- 叶子**拷贝**它需要的值（`ComparisonMatchExpression` 把右值包进自己的 BSONObj），所以解析完成后原过滤文档可以销毁——
  `testFilterOutlivesInput` 验证这一点。Step 2 以来反复出现的悬空视图问题在这里被提前规避。
- 嵌套深度上限 100；解析过程内部用 `uassert`，在 `parse()` 边界统一转成 `Status`。
  第一次写深度测试时用了 150 层 `$and: [...]`，结果先撞上了 `fromjson` 的 200 层 BSON 嵌套上限（每层 `$and` 占两层 BSON）。
  改用 `$not` 嵌套，并顺手让 `parseOperators` 也检查深度（原来只有 `parseFilter` 检查，纯 `$not` 链会绕过它）。

### 8. 接入 CRUD

`Helpers::find(opCtx, nss, filter, limit)` 和 `Helpers::deleteMatching(..., justOne)` 解析过滤器后做全表扫描。
删除先收集 RecordId、再在一个 UOW 中删除，避免扫描看到自己的删除。
shell 的 `find` / `findOne` / `countDocuments` / `deleteOne` / `deleteMany` 现在都接受任意过滤条件。

全表扫描 + 逐文档 `matchesBSON` 是查询执行最朴素的形式；Step 8 会把它拆成可组合的执行阶段（PlanStage），
Step 10、11 再用索引避免扫描全表。

## 文件清单

```
src/mongo/db/matcher/match_details.h
src/mongo/db/matcher/path.{h,cpp}                  traversePath
src/mongo/db/matcher/expression.{h,cpp}            基类、AlwaysTrue/False、And/Or/Nor/Not
src/mongo/db/matcher/expression_leaf.{h,cpp}       比较、正则、$mod、$exists、$in、$type
src/mongo/db/matcher/expression_array.{h,cpp}      $elemMatch（两种）、$size
src/mongo/db/matcher/expression_parser.{h,cpp}
src/mongo/db/dbhelpers.{h,cpp}                     + find / deleteMatching
src/mongo/shell/shell_session.cpp                  过滤条件、deleteMany
tests/test_matcher_path.cpp                        路径遍历（值与下标）
tests/test_matcher.cpp                             约 170 个匹配/不匹配用例
tests/test_expression_parser.cpp                   规范形式、25 种错误、深度、生命周期
```

## 验证

```bash
cmake --build build && ctest --test-dir build --output-on-failure
# 100% tests passed out of 27，零警告
```

## 思考题

1. `{a: {$gt: 2, $lt: 4}}` 匹配 `{a: [1, 5]}`。如果你是 MongoDB 的设计者，会改变这个语义吗？代价是什么？
2. 为什么 `{a: [1, 2]}` 访问值时要在元素之后再访问数组本身？去掉这一步，哪些查询会出错？
3. `{"a.b": null}` 匹配 `{a: 5}` 但不匹配 `{a: []}`，这一不对称从何而来？
4. `$ne` 为什么不能定义为"每个元素都不等于"？两种定义在 `{a: []}` 上有什么区别？
5. 类型括号使 `{a: {$gt: 5}}` 不匹配字符串。那 `sort({a: 1})` 时字符串和数字怎么排？（回顾 Step 4）

## 下一步

Step 8：执行引擎——`PlanStage` 的 `work()` 状态机、`WorkingSet`、CollectionScan / Fetch / Filter / Sort / Skip / Limit / Projection，
`PlanExecutor` 驱动执行，以及支持 `getMore` 的游标。shell 将支持 `find(filter, projection).sort(...).skip(...).limit(...)`。
