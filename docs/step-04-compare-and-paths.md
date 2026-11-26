# Step 4：BSON 比较与字段路径

## 目标

后面的查询匹配、排序、索引、`$group` 都建立在两个基础能力上：

1. **比较**：任意两个 BSON 值（甚至不同类型）之间都有确定的全序。
2. **字段路径**：`a.b.0.c` 如何穿过嵌套对象和**数组**找到值。

本步实现：

- `canonicalizeBSONType`：跨类型排序。
- `compare_numbers.h`：int / long / double 之间精确的数值比较（含 NaN）。
- `BSONElement::woCompare`、`BSONObj::woCompare`（带排序方向模式）、`BSONElementCmpWithoutField`、`BSONObjCmp`。
- `FieldRef`：点路径的解析与操作。
- `dotted_path_support`：三种路径取值语义，包括 MongoDB 的"数组隐式展开"。

## MongoDB 是怎么做的

| MongoDB | mini-mongo | 简化 |
|---------|-----------|------|
| `bson/bsontypes.h` `canonicalizeBSONType` | `bson/bsontypes.{h,cpp}` | 相同数值 |
| `base/compare_numbers.h` | 同名 | 去掉 Decimal128 |
| `BSONElement::woCompare` / `compareElements`（`ComparisonRulesSet`、`StringData::ComparatorInterface`） | `bson/bsonelement.cpp` | 只有"是否比较字段名"一个开关；无 collation |
| `BSONObj::woCompare(other, ordering, rules)` | `bson/bsonobj.cpp` | 相同语义 |
| `SimpleBSONElementComparator` / `SimpleBSONObjComparator` | `BSONElementCmpWithoutField` / `BSONObjCmp` | 只提供 less-than 仿函数 |
| `db/field_ref.{h,cpp}` | 同名 | 用 `vector<string>` 存各部分（MongoDB 存偏移量以避免分配） |
| `db/bson/dotted_path_support.{h,cpp}` | 同名 | 相同语义 |

## 设计

### 1. 跨类型的规范顺序

MongoDB 的集合是无模式的：同一个字段可能在一个文档里是数字、在另一个里是字符串。排序和索引必须能比较它们：

```
MinKey(-1) < undefined/缺失(0) < null(5) < 数字(10) < 字符串/Symbol(15) < 对象(20) < 数组(25)
  < BinData(30) < ObjectId(35) < bool(40) < Date(45) < Timestamp(47) < 正则(50) < ... < MaxKey(127)
```

- **int / long / double / decimal 共享一个规范值 10**：`1`、`1.0`、`NumberLong(1)` 相等，按数值比较。
- **String 与 Symbol 共享 15**：Symbol 是废弃类型，按字符串处理。
- 注释里那句"改变这个顺序会让磁盘上的所有索引失效"是认真的：索引的 B 树就是按这个顺序组织的（Step 10）。

`woCompare` 的流程：

```
类型不同 → 比较规范类型值，不等则返回
considerFieldName → 比较字段名
compareElements   → 按类型比较值
```

### 2. 各类型的值比较

| 类型 | 规则 |
|------|------|
| null / undefined / MinKey / MaxKey | 无值，规范类型相同即相等 |
| bool | false < true |
| 数字 | 见下节 |
| 字符串 | **按 UTF-8 字节**比较（`"B" < "a"`）；带长度，可含 NUL。collation 不在本项目范围 |
| 对象 / 数组 | 递归 `woCompare`，**总是比较字段名**；逐元素比，短的（前缀）排前 |
| BinData | 先比**长度**，再比子类型，再比字节 |
| ObjectId | 12 字节 `memcmp`（因此按时间排序，见 Step 3） |
| Date | **有符号** int64（1970 年前的日期为负） |
| Timestamp | **无符号** (秒, 自增) |
| 正则 | 先比 pattern，再比 flags |

注意对象比较的含义：BSON 文档是**有序**的字段列表，`{a: 1, b: 2}` 与 `{b: 2, a: 1}` 不相等。
这就是为什么在 MongoDB 里 `{"addr": {"city": "x", "zip": 1}}` 精确匹配对字段顺序敏感。

### 3. 精确的跨类型数值比较

把 long 转成 double 再比较是错的：double 只有 53 位尾数，`2^53 + 1` 转成 double 后变成 `2^53`。

```cpp
int compareLongToDouble(long long l, double d) {
    if (isnan(d)) return 1;                       // NaN 小于所有数
    if (|l| <= 2^53) return compareDoubles(l, d); // l 可以精确转换
    if (d >= 2^63) return -1;                     // d 超出 long 范围（含 +Inf）
    if (d < -2^63) return 1;
    return compareLongs(l, (long long)d);         // 此时 |l| > 2^53，截断 d 的小数部分不会改变大小关系
}
```

其中 `2^63` 用 `-(double)LLONG_MIN` 得到，它恰好能被 double 精确表示（而 `LLONG_MAX` 不能）。

**NaN 的约定**：NaN == NaN，且 NaN 小于所有其他数字（包括 -Inf）。IEEE 754 中 NaN 与任何值比较都是 false，
无法排序；MongoDB 需要全序，所以人为规定了它的位置。

### 4. BSONObj::woCompare 与排序方向

```cpp
int woCompare(const BSONObj& other, const BSONObj& ordering = {}, bool considerFieldName = true);
```

`ordering` 是一个与键同位置对应的模式，如 `{a: 1, b: -1}`：第 i 个元素的比较结果在 `ordering` 第 i 个值为负时取反。
这正是复合索引 `{a: 1, b: -1}` 的键比较方式（Step 10），以及 `sort({a: 1, b: -1})`（Step 8）。

`BSONElementCmpWithoutField` 只比较值，用于 `std::set<BSONElement>`：`{1, 1.0, NumberLong(1)}` 去重后只剩一个元素——
这就是 `distinct`、`$in`、多键索引键去重所需要的语义。

### 5. FieldRef

```cpp
FieldRef path("a.b.0.c");
path.numParts();                       // 4
path.getPart(2);                       // "0"
path.isNumericPathComponentStrict(2);  // true："0"、"12" 是；"01" 不是
path.dottedField(1);                   // "b.0.c"
FieldRef("a").isPrefixOf(FieldRef("a.b"));  // true；但不是 "ab" 的前缀
```

"严格数字"规则（无前导零）决定一个路径部分能否被当作数组下标：`a.01` 中的 `01` 只会被当作字段名。
更新操作（`$set: {"a.0": ...}`，Step 9）和投影都依赖它。

`compare` 按部分比较，所以 `"a" < "a.b" < "a0" < "b"`；`isPrefixOf` 后续用于检测更新冲突（`$set: {a: 1, "a.b": 2}` 非法）。

### 6. 三种路径取值语义

```
doc = {a: [{b: 1}, {b: [2, 3]}], s: {t: 4}}
```

| 函数 | `"a.b"` 的结果 | 用途 |
|------|---------------|------|
| `extractElementAtPath` | EOO（不展开数组） | 简单取值、内部元数据 |
| `extractElementAtPathOrArrayAlongPath` | 返回数组 `a`，`path` 前进到 `"b"` | 调用者自己处理数组 |
| `extractAllElementsAlongPath` | `{1, 2, 3}` | **查询匹配、索引键生成** |

`extractAllElementsAlongPath` 是 MongoDB "数组隐式展开"语义的核心：

```
extract(obj, "left.rest"):
    e = obj[left]
    e 是对象 → extract(e, rest)
    e 是数组:
        rest 以数字开头（"a.1.b"）→ 当作下标：extract(e 作为对象, rest)
        否则 → 对数组中每个对象/数组元素 extract(item, rest)；记录 arrayComponents
    其他 → 无结果
extract(obj, "last"):
    e 是数组且 expandArrayOnTrailingField → 每个数组元素都是一个结果；记录 arrayComponents
    否则 → e 本身
```

几个细节：

- **嵌套数组不展开**：`{a: [[{b: 1}]]}` 用 `"a.b"` 取不到值。外层数组展开后得到的元素是数组 `[{b: 1}]`，
  在它上面找字段 `"b"` 失败。这与 MongoDB 查询 `{"a.b": 1}` 不匹配该文档的行为一致。
- **末尾数组展开**：`{a: {b: [1, 2]}}` 的 `"a.b"` 得到 `1`、`2` 两个值——所以 `{"a.b": 1}` 能匹配它。
  `expandArrayOnTrailingField = false` 时整个数组作为一个值（`{"a.b": [1, 2]}` 整体相等匹配需要它）。
- **arrayComponents**：记录路径在哪些位置（第几个部分）穿过了数组。索引用它判断自己是不是"多键索引"，
  以及在哪些路径分量上是多键的——查询规划器据此决定索引边界能否合并（Step 10、11）。
- **字面量带点的字段名优先**：`extractElementAtPath({"x.y": 3}, "x.y")` 先尝试整个字符串作为字段名。

## 一个被测试抓到的 bug

第一次运行时 `test_bson_compare` 崩溃，错误信息是"不支持的 BSON 类型 invalid"。原因在测试本身：

```cpp
const BSONElement a = BSON("a" << 1).firstElement();   // 临时 BSONObj 在分号处销毁
a.woCompare(b);                                        // a 指向已释放的内存
```

这正是 Step 2 文档里警告过的 `BSONElement` 悬空问题——即使知道规则也很容易写错。
改为先把 `BSONObj` 存进局部变量。

## 文件清单

```
src/mongo/base/compare_numbers.h                 跨类型数值比较
src/mongo/bson/bsontypes.{h,cpp}                 + canonicalizeBSONType
src/mongo/bson/bsonelement.{h,cpp}               + ok / canonicalType / woCompare / compareElements / binaryEqual(Values)
                                                 + BSONElementCmpWithoutField
src/mongo/bson/bsonobj.{h,cpp}                   + woCompare / getObjectField / BSONObjCmp
src/mongo/db/field_ref.{h,cpp}                   FieldRef
src/mongo/db/bson/dotted_path_support.{h,cpp}    三种路径取值；BSONElementSet / MultiSet / MultikeyComponents
tests/test_bson_compare.cpp                      规范顺序（两两比较 30+ 个值）、数值精度、对象/排序方向
tests/test_field_ref.cpp
tests/test_dotted_path.cpp
```

## 验证

```bash
cmake --build build && ctest --test-dir build --output-on-failure
# 100% tests passed out of 17，零警告
```

## 思考题

1. 为什么 undefined 和"字段缺失"（EOO）的规范类型相同？这对 `sort({a: 1})` 时缺失 `a` 的文档意味着什么？
2. 如果用 `(double)l < d` 比较 long 和 double，构造一个结果错误的例子。
3. `{a: [1, 5]}` 会被查询 `{a: {$gt: 2, $lt: 4}}` 匹配吗？用本步的 `extractAllElementsAlongPath` 解释。（Step 7 会给出答案）
4. 为什么 `"01"` 不被当作数组下标？如果当作下标，`$set: {"a.01": x}` 和 `$set: {"a.1": x}` 会发生什么冲突？

## 下一步

Step 5：存储引擎接口——`RecordId`、`RecordData`、`RecordStore`（insert / update / delete / 游标）及其内存实现，
这是 MongoDB 与 WiredTiger 之间的那层抽象。
