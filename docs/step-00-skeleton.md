# Step 0：项目骨架

## 目标

搭好一个能持续演进的工程骨架，后续每一步只往里"加模块"：

1. CMake 工程：服务端代码是静态库 `minimongo_core`，`mongod` 和测试都链接它。
2. 目录结构与 include 写法模仿 MongoDB（`#include "mongo/base/status.h"`），便于对照源码阅读。
3. MongoDB 的两套错误处理机制：**`Status` 返回值** 与 **`DBException` 异常**，以及它们之间的转换。
4. 零依赖的小测试框架 + ctest 集成。
5. `mongod` 可执行文件雏形（`--version` / `--help`）。

## MongoDB 是怎么做的

| MongoDB | 说明 | mini-mongo |
|---------|------|-----------|
| `base/error_codes.yml` + `generate_error_codes.py` | 所有错误码集中在 YAML，构建时生成 `ErrorCodes` 类 | `base/error_codes.h` 用 X-macro 代替代码生成，数值保持一致 |
| `base/status.h` | `Status`：OK 或 (code, reason, extraInfo) | `base/status.h`（去掉 extraInfo） |
| `base/status_with.h` | `StatusWith<T>`：值或错误 | `base/status_with.h` |
| `util/assert_util.h` | `DBException`、`uassert`/`massert`/`invariant` 等宏 | `util/assert_util.h` |
| `db/mongod_main.cpp` | 服务端入口 | `db/mongod_main.cpp` |
| SCons + `*_test.cpp`（mongo unittest 框架） | 构建与测试 | CMake + `tests/check.hpp` |

## 设计

### 1. ErrorCodes

MongoDB 的错误码是**全局唯一的整数**，客户端/驱动依赖这些数值（例如 `11000` 一定是 `DuplicateKey`）。
我们只保留后续步骤会用到的子集，但数值与 MongoDB 完全相同：

```cpp
#define MINI_MONGO_ERROR_CODES(X) \
    X(OK, 0) X(InternalError, 1) X(BadValue, 2) ... X(DuplicateKey, 11000)

class ErrorCodes {
public:
    enum Error : int { OK = 0, InternalError = 1, ... };
    static std::string errorString(Error code);  // 未命名的码返回 "Location<code>"
};
```

为什么 `Error` 是底层为 `int` 的**非 enum class**：MongoDB 里大量 `uassert(13111, ...)` 直接用一个
数字作为"位置码（location code）"，它不在 YAML 里，但也要能当 `ErrorCodes::Error` 传递。
`errorString` 对这类码返回 `Location13111`，与 MongoDB 行为一致。

X-macro 的好处：枚举定义和 `errorString` 的 `switch` 都由同一张表展开，不会不同步——这正是 MongoDB
用代码生成器解决的问题。

### 2. Status：便宜的错误返回值

```cpp
class Status {
    struct ErrorInfo { ErrorCodes::Error code; std::string reason; };
    std::shared_ptr<const ErrorInfo> error_;   // OK 时为空指针
};
```

关键设计（与 MongoDB 相同）：

- **OK 状态只是一个空指针**。数据库中绝大多数调用都成功，`return Status::OK();` 的成本应当接近返回一个指针。
  MongoDB 用侵入式引用计数 `boost::intrusive_ptr<const ErrorInfo>`，我们用 `std::shared_ptr` 简化。
- **错误信息不可变且共享**，拷贝 `Status` 只增加引用计数。
- `Status(ErrorCodes::OK, "xxx")` 构造出 OK，reason 被忽略。
- **相等比较只比较错误码**，不比较 reason：`status == ErrorCodes::BadValue` 是常见写法。
- `withContext("parsing filter")` 生成 `"parsing filter :: caused by :: <原 reason>"`，
  这是 MongoDB 在错误逐层上抛时拼接上下文的统一格式，你在 mongosh 里看到的 `caused by` 就来自这里。

### 3. StatusWith\<T\>

```cpp
StatusWith<int> parsePositive(int v) {
    if (v <= 0) return Status(ErrorCodes::BadValue, "not positive");  // 隐式构造
    return v;                                                           // 隐式构造
}
```

内部是 `Status status_ + std::optional<T> value_`。用错误 Status 构造时要求它非 OK（`invariant`），
对错误对象调用 `getValue()` 也会触发 `invariant`。

### 4. 异常体系与断言宏

MongoDB 同时使用两种风格：底层/性能敏感的代码返回 `Status`，上层（命令处理、查询执行）大量使用异常，
因为一个查询可能深入十几层调用，逐层检查 `Status` 太啰嗦。两者可以互相转换：

```
Status ──uassertStatusOK()──▶ AssertionException
AssertionException ──toStatus()──▶ Status   （命令层 catch 后转成 {ok: 0, code, errmsg}）
```

```cpp
class DBException : public std::exception { Status status_; std::string what_; };
class AssertionException : public DBException { ... };
```

| 宏 | 含义 | 失败时 |
|----|------|--------|
| `uassert(code, msg, expr)` | **u**ser assert：用户输入错误 | 抛 `AssertionException` |
| `massert(code, msg, expr)` | **m**sg assert：内部错误，但可恢复 | 打印到 stderr 后抛 `AssertionException` |
| `invariant(expr)` | 程序不变量，失败说明有 bug | 打印位置后 `std::abort()` |
| `uassertStatusOK(status)` | Status → 异常 | 抛 `AssertionException` |

`uassert` 是宏而不是函数，原因是 **msg 惰性求值**：只有条件失败时才构造错误消息字符串，
成功路径没有任何字符串拼接开销（`test_assert_util.cpp` 中的 `testUassertMessageIsLazy` 验证了这一点）。

MongoDB 中 `invariant` 失败会打印栈回溯并终止进程——宁可崩溃也不要在数据状态不一致时继续写数据。

### 5. mongod 雏形

`mongod_main.cpp` 解析命令行：

- `--version` 输出 `db version v0.0.0 (mini-mongo step 0)`（前缀与真实 `mongod --version` 一致）。
- `--help` 输出用法。
- 未知参数 → `uasserted(BadValue, ...)`；无参数 → `uasserted(NotImplemented, ...)`。
- `main()` 捕获 `DBException`，打印 `Error: <Code>: <reason>`，返回 1。

这演示了异常从业务逻辑一路抛到最外层统一处理的模式，Step 13 的命令分发也会采用相同结构。

### 6. 测试

`tests/check.hpp` 提供 `CHECK`、`CHECK_EQ`、`CHECK_THROWS`、`CHECK_THROWS_CODE`（断言抛出的
`DBException` 带指定错误码）和 `testing::report()`。每个测试文件是独立可执行程序，通过
`minimongo_unit_test(name)` 注册到 ctest。`mongod` 的冒烟测试用 ctest 的 `PASS_REGULAR_EXPRESSION` 检查输出。

## 文件清单

```
CMakeLists.txt
src/mongo/base/error_codes.{h,cpp}   ErrorCodes
src/mongo/base/status.{h,cpp}        Status
src/mongo/base/status_with.h         StatusWith<T>, uassertStatusOK(StatusWith)
src/mongo/util/assert_util.{h,cpp}   DBException, uassert/massert/invariant
src/mongo/util/version.h             版本字符串
src/mongo/db/mongod_main.cpp         mongod 入口
tests/check.hpp                      测试宏
tests/test_status.cpp                ErrorCodes / Status / StatusWith 测试
tests/test_assert_util.cpp           断言宏与异常测试
```

## 验证

```bash
cmake --build build && ctest --test-dir build --output-on-failure
# 100% tests passed out of 4
./build/mongod --version
# db version v0.0.0 (mini-mongo step 0)
```

## 思考题

1. 为什么 MongoDB 的 OK `Status` 不分配内存？如果每次返回 OK 都 `new` 一个对象会有什么后果？
2. `uassert` 和 `invariant` 的边界在哪里？"集合不存在"应该用哪个？"B 树节点的 key 数量为负"呢？
3. 为什么错误码数值必须全局稳定、永不复用？（提示：驱动程序和客户端的重试逻辑）

## 下一步

Step 1：BSON 编码——实现 `BufBuilder` 与 `BSONObjBuilder`，把 `{name: "Alice", age: 30}` 写成 BSON 字节。
