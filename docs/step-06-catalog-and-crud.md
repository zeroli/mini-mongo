# Step 6：Catalog 与基本 CRUD

## 目标

把前面的 BSON 和存储层串起来，第一次能"像用 MongoDB 一样"操作数据：

1. `NamespaceString`：`db.collection` 命名空间与命名规则。
2. `Collection`：在 RecordStore 之上加入 BSON 语义——`_id` 唯一、`_id` 不可变。
3. `CollectionCatalog`：命名空间 → Collection 的事务性注册表。
4. `ServiceContext`：进程级状态（存储引擎 + catalog），`OperationContext` 指回它。
5. `createCollection` / `dropCollection` / `dropDatabase`。
6. `fixDocumentForInsert`：插入前的文档校验与 `_id` 补全。
7. `Helpers`：进程内 CRUD；插入时**隐式建集合**。
8. `mongo` 可执行文件：一个类 mongosh 的 shell（目前在进程内运行服务端）。

```
$ ./build/mongo
test> use shop
switched to db shop
shop> db.users.insertOne({name: "Alice", age: 30})
{ acknowledged: true, insertedId: ObjectId('6b079c1f982662fd954826a0') }
shop> db.users.insertMany([{_id: 1, name: "Bob"}, {_id: 2, name: "Carol"}])
{ acknowledged: true, insertedIds: { 0: 1, 1: 2 } }
shop> db.users.insertOne({_id: 1})
MongoServerError[DuplicateKey]: E11000 duplicate key error collection: shop.users index: _id_ dup key: { _id: 1 }
shop> db.users.find()
{ _id: ObjectId('6b079c1f982662fd954826a0'), name: "Alice", age: 30 }
{ _id: 1, name: "Bob" }
{ _id: 2, name: "Carol" }
shop> db.users.countDocuments()
3
shop> show collections
users
```

## MongoDB 是怎么做的

| MongoDB | mini-mongo | 简化 |
|---------|-----------|------|
| `db/namespace_string.{h,cpp}`、`db/database_name.h`（含租户） | `db/namespace_string.{h,cpp}` | 无租户；字符串直接存 |
| `db/catalog/collection.h` + `collection_impl.cpp` + `collection_write_path.cpp` | `db/catalog/collection.{h,cpp}` | 无 UUID、无选项、无索引（Step 10） |
| `db/catalog/collection_catalog.{h,cpp}`（按 UUID 的不可变 COW 结构） | 同名 | `std::map<NamespaceString, shared_ptr<Collection>>` |
| `db/catalog/database_holder*.cpp`、`database_impl.cpp` | — | 数据库只是 catalog 中命名空间的前缀 |
| `db/catalog/create_collection.cpp`、`drop_collection.cpp`、`drop_database.cpp` | `db/catalog/create_collection.{h,cpp}` | 三个函数放一个文件 |
| `db/storage/durable_catalog*`（持久化 ns → ident） | `ServiceContext::newCollectionIdent()` | 仅内存，Step 16 持久化 |
| `db/service_context.h`（Decoration 机制） | `db/service_context.h` | 直接持有成员 |
| `db/ops/insert.cpp`（`fixDocumentForInsert`、`userAllowedCreateNS`） | `db/ops/insert.{h,cpp}` | 去掉 Timestamp(0,0) 替换与深度检查 |
| `db/dbhelpers.{h,cpp}` | 同名 | 只有 insert/findAll/findById/deleteById/count |
| mongosh（Node.js + JavaScript） | `shell/shell_session.{h,cpp}` + `shell/shell_main.cpp` | 固定语法，进程内调用 |

## 设计

### 1. NamespaceString

```
"shop.orders.2024"  →  db = "shop"，coll = "orders.2024"
```

只有**第一个点**分隔库名与集合名，所以集合名可以带点（`db.a.b.find()` 中集合是 `a.b`）。

| 规则 | 数据库名 | 集合名 |
|------|---------|--------|
| 非空 | ✓ | ✓ |
| 长度 | ≤ 63 字节 | 整个命名空间 ≤ 255 字节 |
| 禁止字符 | `/ \ . 空格 " $ NUL`；Windows 上还有 `* < > : \| ?` | `$ NUL`，且不能以 `.` 开头 |
| 保留 | — | `system.*` 用户不能创建 |

数据库名的限制来自历史：MMAPv1 时代每个库是一个**目录**，库名直接成为路径名，所以必须是合法的文件名。

### 2. 分层：Collection 在 RecordStore 之上加了什么

| RecordStore（Step 5） | Collection（本步） |
|----------------------|-------------------|
| 字节串 | BSON 文档 |
| RecordId 唯一 | **`_id` 唯一**（DuplicateKey，错误码 11000） |
| 任意更新 | **`_id` 不可变**（ImmutableField） |
| 无大小限制 | 文档 ≤ 16MB |

`_id` 唯一性目前用**全表扫描**检查——插入 n 个文档是 O(n²)。这是故意的过渡方案：
Step 10 引入 `_id` 索引后，`findRecordIdById` 会变成一次 B 树查找。注意相等的判断用的是 Step 4 的
`woCompare`：`1`、`1.0`、`NumberLong(1)` 是**同一个** `_id`，与索引键的语义一致。
错误消息与 MongoDB 完全相同：`E11000 duplicate key error collection: shop.users index: _id_ dup key: { _id: 1 }`。

### 3. fixDocumentForInsert

```
文档 > 16MB                        → BadValue
_id 出现两次                        → BadValue
_id 是数组 / 正则 / undefined       → InvalidIdField (53)
_id 是含 $ 开头字段的对象           → DollarPrefixedFieldName (52)
_id 已是第一个字段                  → 原样返回（共享缓冲区，零拷贝）
否则                                → 重建：_id（缺失则生成 ObjectId）放在最前，其余字段保持顺序
```

**为什么 `_id` 必须在最前**：`_id` 是最常被读取的字段（唯一性检查、按 `_id` 查找、复制），
放在第一个位置，`doc.firstElement()` 就能 O(1) 拿到它，而不用线性扫描（Step 2 讲过 BSON 没有字段索引）。

**为什么 `_id` 不能是数组**：`_id` 索引是唯一索引，而数组在索引中会展开成多个键（多键索引，Step 10）。
一个文档在唯一索引中占多个键会让"唯一"的含义变得混乱。

**为什么由服务器而不是存储层生成 `_id`**：实际上 MongoDB 驱动通常在客户端就生成 `_id`（ObjectId 不需要协调，见 Step 3），
这样驱动重试插入时 `_id` 不变，重复插入会被 DuplicateKey 拦下而不是插入两份。服务器只为没有 `_id` 的文档补上。

### 4. CollectionCatalog：事务性的注册表

```cpp
void registerCollection(opCtx, shared_ptr<Collection>);   // 回滚时移除
void deregisterCollection(opCtx, nss);                    // 立即移除，回滚时放回
```

catalog 的修改也走 Step 5 的 `onRollback` 机制，所以这些组合操作都是原子的：

| 操作 | 涉及的修改 | 回滚时（逆序撤销） |
|------|-----------|-------------------|
| `createCollection` | 存储引擎建表 → catalog 注册 | 注销 → 删表 |
| `dropCollection` | catalog 注销 → 存储引擎**提交时**删表 | 重新注册（表根本没删） |
| 插入到不存在的集合 | 建表 → 注册 → 插入记录 | 删记录 → 注销 → 删表 |

`testFailedInsertDoesNotCreateCollection` 和 `testCatalogChangesRollBack` 验证了这些情况。

**数据库不是独立对象**：MongoDB 中一个数据库"存在"当且仅当它至少有一个集合。`show dbs` 就是 catalog 中所有命名空间前缀去重；
`dropDatabase` 就是删除该前缀下的所有集合。

**ident 与命名空间解耦**：`ServiceContext::newCollectionIdent()` 生成 `collection-0`、`collection-1`……
命名空间只存在于 catalog 中。将来 `renameCollection` 只需要修改 catalog，不需要移动数据。

### 5. ServiceContext 与 OperationContext

```
ServiceContext（进程唯一）
   ├── KVEngine（存储引擎）
   ├── CollectionCatalog
   └── makeOperationContext() → OperationContext（每个操作一个）
                                   ├── getServiceContext()
                                   └── RecoveryUnit（来自 KVEngine）
```

`CollectionCatalog::get(opCtx)` 是 MongoDB 的惯用写法：任何代码只要拿到 opCtx 就能找到全局状态，不需要层层传参。
MongoDB 用 "Decoration" 机制让各模块往 ServiceContext 上挂自己的状态，我们直接用成员变量。

### 6. Shell

shell 的执行流程：

```
"db.a.b.insertMany([{x: 1}, {x: 2}]);"
  去掉结尾分号
  callee = "a.b.insertMany"  →  最后一个点之后是方法名，之前是集合名 "a.b"
  参数   = fromjson("[" + "[{x: 1}, {x: 2}]" + "]")  →  { 0: [ {x: 1}, {x: 2} ] }
  executeCollectionMethod("a.b", "insertMany", args)
```

用 Step 3 的 `fromjson` 解析参数列表是个小技巧：把参数用 `[ ]` 包起来就是一个 JSON 数组，
嵌套、引号、`ObjectId(...)`、`new Date(...)` 都自动支持了。

输出格式模仿 mongosh：

| 语句 | 输出 |
|------|------|
| `insertOne` | `{ acknowledged: true, insertedId: ... }` |
| `insertMany` | `{ acknowledged: true, insertedIds: { 0: ..., 1: ... } }`；**有序**：遇错即停，之前的插入保留 |
| `deleteOne` | `{ acknowledged: true, deletedCount: n }` |
| `drop` | `true` / `false`（集合不存在时不报错） |
| 服务端错误 | `MongoServerError[DuplicateKey]: E11000 ...` |
| 语法错误 | `SyntaxError: ...` |

查询条件（`find({age: {$gt: 30}})`）在 Step 7 实现；目前 `find` / `countDocuments` 只接受空条件，
`findOne` / `deleteOne` 只接受 `{_id: v}`，其他条件返回 `NotImplemented`。

**进程内运行**：真正的 `mongo` shell 通过网络连接 `mongod`。在 Step 14 实现 wire protocol 之前，
我们的 shell 直接在进程里创建 `ServiceContext`，数据随进程结束而消失。
`--eval` 可以重复使用，按顺序执行多条语句（ctest 的 `shell_eval` 用它做冒烟测试）。

## 遇到的问题

- `-Wdangling-reference`：测试中 `NamespaceString("shop", "orders").ns()` 返回的是临时对象内部字符串的引用。
  这又是一个"视图 / 引用比所指对象活得久"的例子（Step 2 的 BSONElement、Step 3 的 StatusWith）。

## 文件清单

```
src/mongo/db/namespace_string.{h,cpp}
src/mongo/db/operation_context.h            + ServiceContext 指针
src/mongo/db/service_context.h
src/mongo/db/catalog/collection.{h,cpp}
src/mongo/db/catalog/collection_catalog.{h,cpp}
src/mongo/db/catalog/create_collection.{h,cpp}   createCollection / dropCollection / dropDatabase
src/mongo/db/ops/insert.{h,cpp}             fixDocumentForInsert / userAllowedCreateNS
src/mongo/db/dbhelpers.{h,cpp}
src/mongo/shell/shell_session.{h,cpp}
src/mongo/shell/shell_main.cpp              mongo 可执行文件
tests/test_namespace_string.cpp
tests/test_catalog.cpp
tests/test_shell_session.cpp
```

## 验证

```bash
cmake --build build && ctest --test-dir build --output-on-failure
# 100% tests passed out of 24，零警告
./build/mongo --eval "db.users.insertOne({_id: 1, name: 'Alice'})" --eval "db.users.find()"
```

## 思考题

1. 为什么 `_id` 的唯一性检查用 `woCompare` 而不是 `binaryEqualValues`？如果用后者，`{_id: 1}` 和 `{_id: 1.0}` 会怎样？
2. `dropCollection` 为什么先从 catalog 注销、而存储表到提交时才删？反过来会有什么问题？
3. `insertMany` 有序模式遇到错误就停止。无序模式（`ordered: false`）应该怎么做？返回什么？
4. 如果两个客户端同时向一个不存在的集合插入文档，会发生什么？（Step 15 的锁会回答这个问题）

## 下一步

Step 7：查询过滤——`MatchExpression` 树：比较操作符、`$in`、`$exists`、`$type`、逻辑操作符、`$elemMatch`、`$size`、`$regex`，
以及最关键的**数组隐式匹配语义**（`{tags: "a"}` 匹配 `{tags: ["a", "b"]}`）。之后 shell 的 `find` 就能带条件了。
