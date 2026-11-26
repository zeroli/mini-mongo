# Step 2：BSON 解析

## 目标

Step 1 能"写" BSON，这一步实现"读"：

1. `BSONElement`：零拷贝地访问一个元素（类型、字段名、值）。
2. `BSONObj` 的遍历（`BSONObjIterator` + 范围 for）、`getField` / `operator[]` / `hasField` / `nFields`。
3. 带类型检查的访问器（`Int()`、`String()`、`Obj()`…）与宽松的数值转换（`numberLong()`…）、`trueValue()`。
4. `validateBSON`：校验不可信字节，防止越界读。
5. 文档大小上限（16MB）。
6. shell 风格的 `toString()`：`{ name: "Alice", tags: [ "a", 1 ] }`。

## MongoDB 是怎么做的

| MongoDB | mini-mongo | 简化 |
|---------|-----------|------|
| `bson/bsonelement.{h,cpp}` | 同名 | 去掉 Decimal128、OID 类（Step 3）、比较（Step 4） |
| `bson/bsonobj.{h,cpp}`（`BSONObjIterator`, `BSONObjStlIterator`） | 同名 | 无 `BSONObj::Traits` 模板参数 |
| `bson/bson_validate.{h,cpp}`（显式栈、三种模式 kDefault/kExtended/kFull） | 同名 | 递归实现，只有一种模式 |
| `bson/util/builder.h`（`BSONObjMaxUserSize`, `BSONObjMaxInternalSize`） | `kBSONObjMaxUserSize`, `kBSONObjMaxInternalSize` | 相同数值 |
| `bson/bson_depth.h`（`kDefaultMaxAllowableDepth = 200`） | `kMaxBSONDepth = 200` | 相同 |

## 设计

### 1. BSONElement：三个字段的视图

```cpp
class BSONElement {
    const char* data_;     // 指向类型字节
    int fieldNameSize_;    // 字段名长度（含 NUL），EOO 为 0
    int totalSize_;        // 整个元素的字节数
};
```

```
data_
 │
 ▼
┌────┬──────────────┬──────────────────┐
│type│ fieldName \0 │ value ...        │
└────┴──────────────┴──────────────────┘
      ◀ fieldNameSize_▶◀── valuesize() ──▶
◀──────────────── totalSize_ ───────────▶
```

构造时就算好 `totalSize_`（MongoDB 也是如此），这样迭代器 `++` 只需 `position += size()`。

**`computeSize` 按类型分三类**（对应 MongoDB 中那张 32 字节的 `kSizeInfoTable`）：

| 类别 | 类型 | 值大小 |
|------|------|--------|
| 固定 | null/undefined/minKey/maxKey = 0, bool = 1, int = 4, double/long/date/timestamp = 8, OID = 12, decimal = 16 | 常量 |
| int32 前缀 | string/code/symbol：4 + len；object/array：len（前缀包含自身）；binData：4 + 1 + len | 读一个 int32 |
| 特殊 | regex：两个 cstring | `strlen` 两次 |

MongoDB 把这张表做成按类型字节索引的 32 字节数组并按缓存行对齐，是热点路径上的微优化；我们用 `switch` 表达同样的逻辑。

**缺失字段返回 EOO 元素**，而不是抛异常或返回 optional。`doc["x"].eoo()` 是 MongoDB 中判断字段是否存在的惯用写法；
EOO 元素指向一个静态的 `0x00` 字节。

**生命周期**：`BSONElement` 只是指针。`BSON("a" << 1)["a"]` 得到的元素指向一个临时对象的缓冲区，
语句结束就悬空了——这是 MongoDB 代码中的经典 bug 来源。`embeddedObject()` 返回的 `BSONObj` 同样是指向父缓冲区的视图。

### 2. 两类访问器

| 风格 | 例子 | 类型不符时 |
|------|------|-----------|
| 原始 | `_numberInt()`, `valuestr()` | 未定义（调用方已确认类型） |
| 检查 | `Int()`, `String()`, `Bool()`, `Date()`, `Obj()` | `uassert(13111, "wrong type for field (s) string != int")`；`Obj()` 是 10065 |
| 宽松 | `numberLong()`, `numberDouble()`, `numberInt()`, `str()` | 返回 0 / 空串 |

宽松数值转换要处理边界：double → long long 时 NaN 变 0，超范围饱和到 `LLONG_MAX/MIN`
（`static_cast` 超范围是未定义行为）。比较 `value >= 2^63` 用的是精确可表示的 `9223372036854775808.0`，
而不是 `LLONG_MAX`（它转成 double 会被舍入成 2^63，导致边界判断错误）。

`trueValue()` 定义了"真值"：EOO、null、undefined、false、各种数值 0 为假，其余（包括空串、空对象）为真。
查询的 `$exists`、聚合的 `$cond`/`$and` 等都会用到。

成员函数名 `String()`、`Bool()`、`Date()` 与 `BSONType` 枚举值同名（MongoDB 的历史包袱），
所以在 `BSONElement` 成员函数内部引用枚举时必须写 `mongo::String`。

### 3. 遍历

```cpp
for (BSONElement e : obj) { ... }                 // BSONObjStlIterator
BSONObjIterator it(obj); while (it.more()) { it.next(); }   // MongoDB 老代码常见写法
```

两者本质相同：从 `objdata + 4` 开始，每次前进 `element.size()`，直到遇到末尾的 EOO 字节（`objdata + objsize - 1`）。

`getField` 是**线性扫描**——BSON 没有字段索引。这就是为什么 MongoDB 鼓励"字段不要太多"，
也是为什么查询执行时要尽量一次遍历提取所有需要的字段。BSON 允许重复字段名，`getField` 返回第一个。

### 4. validateBSON：信任边界

`BSONElement` 的所有访问都**假设字节合法**：如果字符串长度字段被篡改为 1GB，`valueStringData()` 就会越界读。
因此来自网络、磁盘的字节必须先经过 `validateBSON(data, maxLength)`：

```
validateObject(data, available, depth):
    depth > 200                     → Overflow
    available < 5                   → InvalidBSON
    size < 5 或 size > available    → InvalidBSON
    最后一字节 != 0                  → InvalidBSON
    对每个元素（直到 EOO 位置）:
        类型字节为 0                 → "EOO before end"
        字段名在 EOO 前没有 NUL      → InvalidBSON
        validateValue(type, ...)    → 按类型检查长度、NUL 结尾、bool ∈ {0,1}、嵌套对象递归
```

关键不变量：每个值的检查范围都是"父文档 EOO 之前的剩余字节"，所以嵌套对象的长度不能吞掉父对象的 EOO。
错误通过 `withContext("in field 'o'")` 逐层带上字段名。

MongoDB 用显式栈代替递归（避免深嵌套导致栈溢出，且更快），并有三种模式：kDefault（结构）、kExtended（额外检查值的合法性）、
kFull（再检查数组下标连续等）。我们的检查介于 kDefault 与 kExtended 之间。

**嵌套深度 200**：限制递归处理（匹配、更新、toString）的栈深度。顶层文档深度为 0。

### 5. 大小上限

| 常量 | 值 | 用途 |
|------|----|------|
| `kBSONObjMaxUserSize` | 16MB | 用户文档上限（插入时检查，Step 6） |
| `kBSONObjMaxInternalSize` | 16MB + 16KB | 构造 `BSONObj` 时的硬上限：内部文档（如 oplog 条目包着一个 16MB 用户文档）需要一点余量 |
| `kBufferMaxSize` | 64MB | `BufBuilder` 上限（Step 1） |

`BSONObj(const char*)` 和 `BSONObj(SharedBuffer)` 构造时检查大小前缀，越界抛 `BSONObjectTooLarge (10334)`，
与 MongoDB 一致。这个检查很便宜（只读 4 字节），是对 `validateBSON` 的补充而不是替代。

### 6. toString

与 MongoDB `BSONElement::toString` 的格式一致：

| 类型 | 输出 |
|------|------|
| double | `%.16g`，整数值补 `.0`（`5.0`），区分于 int |
| int / long | `30` |
| string | `"Alice"`（不转义，与 MongoDB 相同） |
| date | `new Date(1000)` |
| regex | `/^a/i` |
| binData | `BinData(0, 01AB)`；16 字节的 subtype 4 显示为 `UUID("...")` |
| null / undefined / minKey / maxKey | `null` / `undefined` / `MinKey` / `MaxKey` |
| object / array | `{ a: 1 }` / `[ 1, 2 ]`，空的为 `{}` / `[]` |

一个小偏差：MongoDB 判断是否补 `.0` 时只检查大写 `E`，而 `%g` 输出小写 `e`，于是 `1e+20` 会被打印成 `1e+20.0`；
我们检查 `.ein` 避免这个问题（`inf`、`nan` 同理）。

### 7. Builder 增加 append(BSONElement)

```cpp
builder.append(element);                 // 原样拷贝（含字段名）
builder.appendAs(element, "newName");    // 拷贝值，换字段名
BSON("y" << doc["o"]);                   // 流式语法走 appendAs
BSON_ARRAY(doc["i"] << doc["s"]);        // 数组 builder 用下标作为新字段名
```

后续的投影、`$project`、更新操作都会大量使用"把已有元素拷贝到新文档"这一操作，而且是直接 `memcpy` 字节，不需要解析值。

## 文件清单

```
src/mongo/base/error_codes.h            + BSONObjectTooLarge (10334)
src/mongo/bson/bsonelement.{h,cpp}      BSONElement
src/mongo/bson/bsonobj.{h,cpp}          + 大小检查、遍历、getField、toString
src/mongo/bson/bson_validate.{h,cpp}    validateBSON
src/mongo/bson/bsonobjbuilder.{h,cpp}   + append(BSONElement), appendAs
tests/test_bsonelement.cpp
tests/test_bsonobj.cpp
tests/test_bson_validate.cpp            手工构造各种损坏字节
```

## 验证

```bash
cmake --build build && ctest --test-dir build --output-on-failure
# 100% tests passed out of 10
```

## 思考题

1. `getField` 是 O(n)。如果一个查询过滤 10 个字段，对每个文档调用 10 次 `getField` 的代价是多少？有什么改进办法？
2. 为什么 `validateBSON` 要求嵌套对象的长度不超过"父对象 EOO 之前"的剩余字节，而不是整个缓冲区剩余字节？
3. 从 WiredTiger 读出的文档需要再 `validateBSON` 吗？从网络收到的呢？
4. 为什么 BSON 允许重复字段名？MongoDB 在插入时会拒绝吗？（提示：试试 `db.c.insertOne({a: 1, a: 2})` 在 shell 中的表现——JS 对象字面量本身就会去重）

## 下一步

Step 3：ObjectId 与 JSON——`OID` 的生成（时间戳 + 进程随机数 + 计数器）、`fromjson()` 解析 shell 风格的 JSON，
之后写测试就可以直接用 `fromjson("{a: 1, b: [1, 2]}")` 了。
