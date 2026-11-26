# Step 1：BSON 编码

## 目标

MongoDB 里的一切——磁盘上的文档、索引键的来源、客户端请求、命令回复——都是 **BSON**。
这一步实现"写 BSON"：

1. `DataView`：与主机字节序无关的小端读写。
2. `SharedBuffer` + `BufBuilder`：可增长的字节缓冲区，带 64MB 上限和"预留字节"机制。
3. `BSONType`：类型字节枚举与 `typeName()`。
4. `BSONObj`（最小版）：持有/引用一段 BSON 字节，`hexDump()` 便于观察。
5. `BSONObjBuilder` / `BSONArrayBuilder`，以及 MongoDB 标志性的 `BSON("a" << 1)` 流式语法。

读取（`BSONElement`、遍历、校验）留到 Step 2。

## MongoDB 是怎么做的

| MongoDB | mini-mongo | 简化 |
|---------|-----------|------|
| `base/data_view.h`（`DataView`/`ConstDataView` + `LittleEndian<T>` 标签） | `base/data_view.h` | 不用 tag 类型，固定小端 |
| `util/shared_buffer.h`（侵入式引用计数，头部放计数器） | `util/shared_buffer.h` | 用 `std::shared_ptr<char[]>` |
| `bson/util/builder.h`（`_BufBuilder<Allocator>` 模板，`BufBuilder`/`StackBufBuilder`） | `bson/util/builder.h` | 只有堆分配版本 |
| `bson/bsontypes.h` | `bson/bsontypes.h` | 相同的枚举值与名字 |
| `bson/bsonobjbuilder.h`（`BSONObjBuilderBase<Derived, B>` CRTP） | `bson/bsonobjbuilder.h` | 无 CRTP，无 `UniqueBSONObjBuilder` |
| `bson/bsonmisc.h`（`BSONNULL`, `MINKEY`, `MAXKEY`） | `bson/bsonmisc.h` | 相同 |
| `util/time_support.h`（`Date_t`） | `util/time_support.h` | 只保留毫秒存取 |

暂不支持：`ObjectId`（Step 3）、`Timestamp`（Step 17 oplog 时引入）、`Decimal128`、`Code`、`DBRef`。

## BSON 格式速览

```
document ::= int32 totalSize  element*  0x00          totalSize 包含自身 4 字节和结尾 0x00
element  ::= byte type  cstring fieldName  value
cstring  ::= 字节* 0x00                                字段名不能包含 NUL
```

| 类型 | 字节 | value 编码 |
|------|------|-----------|
| double | `0x01` | 8 字节 IEEE754 小端 |
| string | `0x02` | int32 长度（含结尾 NUL）+ 字节 + `0x00` |
| object | `0x03` | 嵌套 document |
| array | `0x04` | 嵌套 document，字段名为 `"0"`、`"1"`… |
| binData | `0x05` | int32 长度 + 子类型字节 + 字节 |
| undefined | `0x06` | 无 |
| bool | `0x08` | 1 字节 0/1 |
| date | `0x09` | int64 毫秒（Unix 纪元） |
| null | `0x0A` | 无 |
| regex | `0x0B` | cstring 模式 + cstring 选项 |
| int | `0x10` | int32 |
| long | `0x12` | int64 |
| minKey / maxKey | `0xFF` / `0x7F` | 无 |

例：`{"hello": "world"}`

```
16 00 00 00                     总长 22
02 68 65 6c 6c 6f 00            type=string, "hello\0"
06 00 00 00 77 6f 72 6c 64 00   长度 6, "world\0"
00                              EOO
```

几个值得注意的设计：

- **长度前缀**：读者可以 O(1) 跳过整个子文档，这是 BSON 相对 JSON 的核心优势（"traversable"）。
  代价是写入时要**先占位、写完再回填**长度。
- **字段名是 cstring、字符串值是带长度的**：所以字段名不能含 NUL，而字符串值可以。
- **数组就是对象**：只是字段名恰好是下标，类型字节不同。这让数组和对象共享几乎所有代码。

## 设计

### 1. DataView：小端读写

BSON 和 wire protocol 规定小端。直接 `*(int*)p` 有两个问题：大端主机上错误；`p` 未对齐时是未定义行为。
`DataView::write<T>` 先 `memcpy` 到同宽度无符号整数，再逐字节移位写出；`read<T>` 反之。
编译器在小端机器上会把这些循环优化成一条 `mov`。

### 2. BufBuilder：可增长缓冲区

```cpp
class BufBuilder {
    SharedBuffer buffer_;      // 容量
    size_t size_;              // 已写字节数
    size_t reservedBytes_;     // 已预留、尚未使用的字节
public:
    void appendNum(char/int/long long/double);
    void appendNum(bool) = delete;     // 防止 bool 被悄悄当成整数写入
    void appendStr(sv, includeEndingNull = true);
    char* skip(n);                     // 占位，稍后回填
    void reserveBytes(n); void claimReservedBytes(n);
    SharedBuffer release();            // 把缓冲区交给 BSONObj，零拷贝
};
```

- **增长策略**：容量翻倍，摊还 O(1)。
- **上限 64MB**（`kBufferMaxSize`），超出时 `msgasserted(13548, ...)`，错误码与 MongoDB 相同。
  注意文档本身的上限是 16MB（Step 2 校验），缓冲区上限更大是因为命令回复等内部结构可能超过 16MB。
- **预留字节**：`BSONObjBuilder` 构造时就 `reserveBytes(1)` 为结尾的 EOO 预留空间，
  之后的 `append` 都会保证"已用 + 预留 ≤ 容量"。于是 `finish()` 写 EOO 时**不可能触发扩容、不可能抛异常**——
  这很关键，因为子 builder 的析构函数会调用 `finish()`，析构函数里抛异常会直接 `std::terminate`。

### 3. BSONObjBuilder

```cpp
class BSONObjBuilder {
    std::unique_ptr<BufBuilder> ownedBuffer_;  // 顶层 builder 自己拥有缓冲区
    BufBuilder& buf_;                          // 实际写入的缓冲区（自己的或父 builder 的）
    int offset_;                               // 本文档在 buf_ 中的起始位置（长度字段位置）
    bool doneCalled_;
};
```

生命周期：

```
构造：  offset_ = buf_.len(); skip(4) 占位长度; reserveBytes(1) 预留 EOO
append：写 type 字节 + 字段名 cstring + value
finish：claimReservedBytes(1); 写 0x00; 在 offset_ 处回填 len - offset_
```

**为什么记 offset 而不是指针**：缓冲区扩容会 `realloc`，之前的指针全部失效，偏移量不会。

**子 builder 直接写进父缓冲区**：

```cpp
BSONObjBuilder address(builder.subobjStart("address"));  // 父写入 03 "address\0"
address.append("city", "Paris");                         // 子在同一缓冲区里继续写
// 析构时自动 finish，回填子文档长度
```

相比"先单独构建子文档再 `append(BSONObj)` 拷贝进去"，省了一次分配和拷贝。约束是：子 builder 完成前不能再往父 builder 写。
MongoDB 的 `~BSONObjBuilder` 也有同样的"如果是子 builder 且没 done，就自动 done"逻辑（见 `needsDone()`）。

**`obj()` vs `done()`**：`obj()` 只用于顶层 builder，结束后把缓冲区 `release()` 给返回的 `BSONObj`（共享所有权，零拷贝）；
`done()` 返回一个不拥有内存的视图。

**重载陷阱**：`append("s", "x")` 若只有 `string_view` 和 `bool` 两个重载，字符串字面量会选 `bool`
（指针→bool 是标准转换，优先于用户定义转换）。所以必须提供 `const char*` 重载。MongoDB 同样如此。

### 4. 流式语法与 BSON 宏

```cpp
BSONObj doc = BSON("name" << "Alice" << "tags" << BSON_ARRAY("a" << "b") << "age" << 30);
```

展开为 `(BSONObjBuilder() << "name" << "Alice" << ...).obj()`。实现靠一个中间类型交替：

```
BSONObjBuilder        << "name"   →  BSONObjBuilderValueStream（记住字段名）
ValueStream           << "Alice"  →  调用 builder.append("name", "Alice")，返回 BSONObjBuilder&
```

`BSON_ARRAY` 类似，`BSONArrayBuilder` 每次 `<<` 都用自增下标作为字段名，`arr()` 返回 `BSONArray`。
`BSONArray` 是 `BSONObj` 的子类，只为在 `append` 重载决议时选中"写 Array 类型字节"的版本。

### 5. BSONObj（最小版）

`BSONObj` = `const char* objdata_` + 可选的 `SharedBuffer ownedBuffer_`：

- 拥有型：从 builder `obj()` 得到，或 `getOwned()` 拷贝得到。
- 视图型：`BSONObj(const char*)`，调用者负责数据存活。

这就是 MongoDB 中 BSONObj 的模型：拷贝一个 `BSONObj` 只是拷贝指针 + 引用计数，非常便宜；
从存储引擎读出的文档通常是视图，需要长期持有时才 `getOwned()`。

## 文件清单

```
src/mongo/base/data_view.h              小端读写
src/mongo/util/shared_buffer.{h,cpp}    引用计数缓冲区
src/mongo/util/time_support.h           Date_t
src/mongo/bson/util/builder.{h,cpp}     BufBuilder
src/mongo/bson/bsontypes.{h,cpp}        BSONType, BinDataType, typeName()
src/mongo/bson/bsonmisc.h               BSONNULL / BSONUndefined / MINKEY / MAXKEY
src/mongo/bson/bsonobj.{h,cpp}          BSONObj（字节视图 + 所有权）, BSONArray
src/mongo/bson/bsonobjbuilder.{h,cpp}   BSONObjBuilder, BSONArrayBuilder, BSON(), BSON_ARRAY()
tests/test_data_view.cpp
tests/test_bufbuilder.cpp
tests/test_bsonobjbuilder.cpp           含 bsonspec.org 的两个官方示例逐字节比对
```

## 验证

```bash
cmake --build build && ctest --test-dir build --output-on-failure
# 100% tests passed out of 7
```

`test_bsonobjbuilder` 中 `testSpecHelloWorld` / `testSpecAwesome` 与 bsonspec.org FAQ 给出的字节完全一致；
`testNestedWithSubBuilder` 验证"子 builder 写入"与"宏 + 拷贝"两种方式产生相同字节。

## 思考题

1. 如果 `finish()` 不预留 EOO 字节，子 builder 析构时扩容失败会发生什么？
2. `{a: 1}` 用 `int` 存是 12 字节，用 `double` 存是 16 字节。旧版 `mongo` shell（JavaScript）里输入的数字默认存成 double，为什么？
3. 为什么 BSON 选择了"长度前缀"而不是 JSON 那样的分隔符？对**读**和**写**分别有什么影响？
4. 数组 `["a", "b"]` 的字段名 `"0"`、`"1"` 占用了额外空间，这样设计换来了什么？

## 下一步

Step 2：BSON 解析——`BSONElement` 零拷贝访问、`BSONObjIterator`、`getField`、`validateBSON`，以及 shell 风格的 `toString()`。
