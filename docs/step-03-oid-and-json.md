# Step 3：ObjectId 与 JSON

## 目标

1. `OID`（ObjectId）：12 字节、全局唯一、按时间有序的 `_id` 默认类型。
2. `Timestamp`：BSON 的 (秒, 自增) 类型（原计划 Step 17 引入，因 JSON 解析需要提前）。
3. `fromjson()`：把 MongoDB 风格的 JSON 解析成 BSON——之后所有测试都能写成 `fromjson("{a: {$gt: 1}}")`。
4. `jsonString()`：BSON → Extended JSON v2（Canonical / Relaxed 两种格式），可以与 `fromjson` 往返。
5. 辅助：hex、base64、ISO-8601 日期格式化与解析。

## MongoDB 是怎么做的

| MongoDB | mini-mongo | 简化 |
|---------|-----------|------|
| `bson/oid.{h,cpp}` | 同名 | 用 `std::random_device` 代替 `SecureRandom` |
| `bson/timestamp.{h,cpp}` | 同名 | 只保留存取与比较 |
| `bson/json.{h,cpp}`（`JParse`） | `bson/json.{h,cpp}` | 不支持 `NumberDecimal`、`DBRef`、`$regex` 旧格式 |
| `bson/generator_extended_{canonical,relaxed}_2_0_0.h` | `bson/json_generator.cpp` | 一个 switch 处理两种格式；不支持 legacy 格式 |
| `util/hex.h`, `util/base64.h`, `util/time_support.h` | 同名 | 只实现需要的函数 |

## 设计

### 1. ObjectId

```
| 0  1  2  3 | 4  5  6  7  8 | 9  10 11 |
|  时间戳(秒) | 进程随机数      | 计数器    |
|  大端      | 进程内固定      | 大端，自增 |
```

- **时间戳大端存储**：`memcmp` 比较 OID 就等于按创建时间比较。于是新插入文档的 `_id` 总是比旧的大，
  `_id` 索引（B 树）的插入集中在最右侧叶子，几乎不发生页分裂。这是 MongoDB 用 OID 而不是 UUIDv4 做默认 `_id` 的关键原因。
- **5 字节进程随机数**：老版本是"3 字节机器号 + 2 字节 pid"，现在改为随机数（避免容器中 pid 相同），进程启动时生成一次。
  `fork()` 之后子进程必须 `regenMachineId()`，否则会与父进程生成相同的 OID。
- **3 字节计数器**：起始值随机，`std::atomic::fetch_add` 保证多线程唯一；同一进程同一秒内最多 2^24 个 OID 不重复。
- **无需协调**：任何客户端/驱动都能独立生成 `_id`，不需要访问服务器——这对分布式插入很重要。
  实际上 MongoDB 驱动通常在客户端生成 `_id`，服务器只在文档缺少 `_id` 时补上（Step 6）。

`minForDate(d)` / `maxForDate(d)` 构造某一秒内最小/最大的 OID，可以把"按创建时间查询"变成 `_id` 上的范围查询。

全局状态（计数器、随机数）放在函数内静态变量里，避免不同编译单元静态初始化顺序问题。

### 2. Timestamp

```cpp
class Timestamp { uint32_t seconds_, increment_; };   // asULL() = seconds << 32 | increment
```

在 BSON 中存为一个小端 uint64，秒在高 32 位，所以按整数比较就是"先按秒、再按自增"排序。
复制的 oplog 用它给每个操作一个全序位置（Step 17）。

### 3. fromjson：MongoDB 风格的 JSON

递归下降解析器，结构对照 MongoDB 的 `JParse`：每个方法返回 `Status`，边解析边写入 `BSONObjBuilder`
（嵌套对象用子 builder 直接写进父缓冲区，Step 1 的设计在这里用上了）。

```
parse    → object | array
object   → '{' [ field ':' value (',' field ':' value)* ] '}'
           若是嵌套对象且第一个字段是 $oid/$date/... → specialObject
array    → '[' [ value (',' value)* ] ']'
value    → object | array | 'string' | "string" | /regex/flags
         | new Date(..) | Date(..) | ISODate(..) | ObjectId(..) | NumberLong(..) | NumberInt(..)
         | Timestamp(t, i) | UUID(..) | true | false | null | undefined | NaN | Infinity | -Infinity
         | number
field    → 带引号的字符串 | [A-Za-z_$][A-Za-z0-9_$]*
```

**数值类型选择**（与 MongoDB 相同）：

| 输入 | BSON 类型 |
|------|----------|
| `1`、`-2147483648` | int（能放进 32 位） |
| `2147483648` | long（能放进 64 位） |
| `9223372036854775808` | double（64 位放不下） |
| `1.0`、`1e3` | double（含 `.` 或指数） |

用 `std::from_chars` 解析数字：不受 locale 影响（`strtod` 在德语 locale 下会把 `,` 当小数点），也不接受 `0x`、`inf` 这类 JSON 中不合法的写法。

**Extended JSON 包装对象只在嵌套位置识别**，且只在"第一个字段"是关键字时识别。`{$gt: 5}`、`{$in: [...]}`
这类查询操作符不是关键字，仍然解析为普通对象。MongoDB 会把 `{$regex: "x"}` 当作旧版正则包装解析，
这会和查询操作符 `$regex` 冲突，所以我们没有支持这个旧格式，只支持 `$regularExpression`。

**`acceptKeyword` 要求关键字后不能紧跟标识符字符**，否则 `trueish` 会被读成 `true` + 垃圾。

**字符串转义**：支持 `\" \' \\ \/ \b \f \n \r \t \uXXXX`，UTF-16 代理对（`\ud83d\ude00`）合并成一个码点后编码为 UTF-8。

**正则字面量** `/a\/b\d/i`：`\/` 只是为了躲开分隔符，去掉反斜杠；其他转义（`\d`）原样保留给正则引擎。

**错误处理**：内部返回 `FailedToParse`，消息带偏移量（`Expecting '}' or ',': offset 6 of input`）；
对外 `fromjson()` 与 MongoDB 一样抛 `uassert 16619`，消息为 `code 9: FailedToParse: ...`。
字段名中的 NUL、嵌套超过 200 层也在解析阶段报错，而不是让 builder 抛出不同的异常。

### 4. jsonString：Extended JSON v2

| 类型 | Relaxed | Canonical |
|------|---------|-----------|
| int | `1` | `{"$numberInt":"1"}` |
| long | `1` | `{"$numberLong":"1"}` |
| double | `1.0`、`0.1` | `{"$numberDouble":"1.0"}` |
| NaN / ±Inf | `{"$numberDouble":"NaN"}` | 同左 |
| date（1970–9999 年） | `{"$date":"1970-01-01T00:00:01.500Z"}` | `{"$date":{"$numberLong":"1500"}}` |
| date（其他） | `{"$date":{"$numberLong":"-1"}}` | 同左 |
| OID | `{"$oid":"..."}` | 同左 |
| binData | `{"$binary":{"base64":"AQI=","subType":"05"}}` | 同左 |
| regex | `{"$regularExpression":{"pattern":"..","options":".."}}` | 同左 |
| timestamp | `{"$timestamp":{"t":1,"i":2}}` | 同左 |
| minKey / maxKey / undefined | `{"$minKey":1}` / `{"$maxKey":1}` / `{"$undefined":true}` | 同左 |

- **Canonical 保留类型**：`fromjson(doc.jsonString(Canonical))` 与原文档**逐字节相等**（测试 `testCanonicalRoundTrip` 覆盖所有支持的类型，包括 `-0.0`、最小次正规数）。
- **Relaxed 便于阅读但会丢类型**：`5LL` 输出为 `5`，再解析回来变成 int。这就是 `mongoexport` 需要 `--jsonFormat=canonical` 选项的原因。
- double 用 `std::to_chars` 输出**最短的、能精确往返的表示**（`0.1` 而不是 `0.10000000000000001`）。
- 字符串按 JSON 规范转义；控制字符输出为 `\u00XX`。

### 5. 日期

`dateToISOStringUTC` / `dateFromISOString` 用 Howard Hinnant 的 `days_from_civil` 算法在"自纪元起的天数"与
公历年月日之间转换，不依赖 `gmtime`/`timegm`（这两个函数在 Windows 上名字不同，且 `time_t` 范围受平台限制）。
负毫秒数需要**向下取整**除法：`-1ms` 是 `1969-12-31T23:59:59.999Z`，不是 `1970-01-01T00:00:00`。

### 6. 顺手修复：StatusWith::getValue() 的悬空引用

GCC 16 的 `-Wdangling-reference` 指出：`hexblob::decode("..").getValue()` 返回的是临时对象内部的引用。
MongoDB 的 `StatusWith` 用引用限定符（ref-qualifier）解决：

```cpp
const T& getValue() const&;   // 左值：返回引用
T& getValue() &;
T getValue() &&;              // 右值（临时对象）：移出并按值返回
```

## 文件清单

```
src/mongo/base/status_with.h            getValue() 增加 & / && 重载
src/mongo/util/hex.{h,cpp}              hexblob::encode / encodeLower / decode
src/mongo/util/base64.{h,cpp}           base64::encode / decode
src/mongo/util/time_support.{h,cpp}     dateToISOStringUTC / dateFromISOString
src/mongo/bson/oid.{h,cpp}              OID
src/mongo/bson/timestamp.{h,cpp}        Timestamp
src/mongo/bson/bsontypes.h              + JsonStringFormat
src/mongo/bson/bsonelement.{h,cpp}      + OID() / _oid() / timestamp() / jsonString()
src/mongo/bson/bsonobj.h                + jsonString()
src/mongo/bson/bsonobjbuilder.{h,cpp}   + append(OID) / append(Timestamp) / genOID()
src/mongo/bson/json.{h,cpp}             fromjson
src/mongo/bson/json_generator.cpp       jsonString 实现
tests/test_encoding.cpp                 hex / base64 / ISO 日期
tests/test_oid.cpp                      OID 生成、解析、有序性；Timestamp
tests/test_json.cpp                     fromjson：类型推断、转义、构造函数、包装对象、23 种错误输入
tests/test_json_generator.cpp           两种格式输出与往返
```

## 验证

```bash
cmake --build build && ctest --test-dir build --output-on-failure
# 100% tests passed out of 14，零警告
```

## 思考题

1. 如果 OID 的时间戳用小端存储，`_id` 索引的插入模式会变成什么样？
2. 同一秒内一个进程能生成多少个不重复的 OID？超过之后会怎样？
3. 为什么 `{"$numberLong": "8"}` 要把数字放在**字符串**里？（提示：JavaScript 的 Number 是 double）
4. 用 UUIDv4 做 `_id` 有什么代价？UUIDv7 呢？

## 下一步

Step 4：BSON 比较与字段路径——跨类型的规范排序（`MinKey < null < 数字 < 字符串 < 对象 < … < MaxKey`）、
`woCompare`、int/long/double 之间的数值比较，以及 `a.b.0.c` 这样的点路径如何穿过数组。
