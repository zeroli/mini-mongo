cmake_minimum_required(VERSION 3.16)

project(minimongo VERSION 0.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# All server code lives in one static library so that mongod and the tests can link it.
add_library(minimongo_core STATIC
  src/mongo/base/error_codes.cpp
  src/mongo/base/status.cpp
  src/mongo/bson/bson_validate.cpp
  src/mongo/bson/bsonelement.cpp
  src/mongo/bson/bsonobj.cpp
  src/mongo/bson/bsonobjbuilder.cpp
  src/mongo/bson/bsontypes.cpp
  src/mongo/bson/json.cpp
  src/mongo/bson/json_generator.cpp
  src/mongo/bson/oid.cpp
  src/mongo/bson/timestamp.cpp
  src/mongo/bson/util/builder.cpp
  src/mongo/client/dbclient_base.cpp
  src/mongo/client/dbclient_connection.cpp
  src/mongo/db/bson/dotted_path_support.cpp
  src/mongo/db/catalog/collection.cpp
  src/mongo/db/catalog/collection_catalog.cpp
  src/mongo/db/catalog/create_collection.cpp
  src/mongo/db/catalog/create_indexes.cpp
  src/mongo/db/catalog/index_catalog.cpp
  src/mongo/db/catalog/index_key_validate.cpp
  src/mongo/db/commands.cpp
  src/mongo/db/commands/aggregate_cmd.cpp
  src/mongo/db/commands/dbcommands.cpp
  src/mongo/db/commands/find_cmd.cpp
  src/mongo/db/commands/generic_commands.cpp
  src/mongo/db/commands/index_commands.cpp
  src/mongo/db/commands/write_commands.cpp
  src/mongo/db/concurrency/d_concurrency.cpp
  src/mongo/db/concurrency/lock_manager.cpp
  src/mongo/db/concurrency/lock_manager_defs.cpp
  src/mongo/db/concurrency/locker.cpp
  src/mongo/db/cursor_manager.cpp
  src/mongo/db/db_raii.cpp
  src/mongo/db/dbhelpers.cpp
  src/mongo/db/exec/collection_scan.cpp
  src/mongo/db/exec/fetch.cpp
  src/mongo/db/exec/idhack.cpp
  src/mongo/db/exec/index_scan.cpp
  src/mongo/db/exec/limit_skip.cpp
  src/mongo/db/exec/multi_plan.cpp
  src/mongo/db/exec/plan_stage.cpp
  src/mongo/db/exec/projection.cpp
  src/mongo/db/exec/sort.cpp
  src/mongo/db/exec/working_set.cpp
  src/mongo/db/exec/write_stages.cpp
  src/mongo/db/field_ref.cpp
  src/mongo/db/index/btree_key_generator.cpp
  src/mongo/db/index/index_access_method.cpp
  src/mongo/db/index/index_descriptor.cpp
  src/mongo/db/matcher/expression.cpp
  src/mongo/db/matcher/expression_array.cpp
  src/mongo/db/matcher/expression_leaf.cpp
  src/mongo/db/matcher/expression_parser.cpp
  src/mongo/db/matcher/path.cpp
  src/mongo/db/namespace_string.cpp
  src/mongo/db/operation_context.cpp
  src/mongo/db/ops/insert.cpp
  src/mongo/db/ops/write_ops.cpp
  src/mongo/db/pipeline/accumulator.cpp
  src/mongo/db/pipeline/document_source.cpp
  src/mongo/db/pipeline/expression.cpp
  src/mongo/db/pipeline/pipeline.cpp
  src/mongo/db/pipeline/projection_executor.cpp
  src/mongo/db/pipeline/value.cpp
  src/mongo/db/query/canonical_query.cpp
  src/mongo/db/query/find.cpp
  src/mongo/db/query/find_command.cpp
  src/mongo/db/query/get_executor.cpp
  src/mongo/db/query/index_bounds.cpp
  src/mongo/db/query/index_bounds_builder.cpp
  src/mongo/db/query/plan_executor.cpp
  src/mongo/db/query/projection.cpp
  src/mongo/db/query/query_planner.cpp
  src/mongo/db/query/sort_pattern.cpp
  src/mongo/db/repl/background_sync.cpp
  src/mongo/db/repl/oplog.cpp
  src/mongo/db/repl/replication_coordinator.cpp
  src/mongo/db/service_context.cpp
  src/mongo/db/service_entry_point.cpp
  src/mongo/db/storage/durable/durable_kv_engine.cpp
  src/mongo/db/storage/durable/file_io.cpp
  src/mongo/db/storage/durable/journal.cpp
  src/mongo/db/storage/durable_catalog.cpp
  src/mongo/db/storage/ephemeral/ephemeral_kv_engine.cpp
  src/mongo/db/storage/ephemeral/ephemeral_record_store.cpp
  src/mongo/db/storage/ephemeral/ephemeral_sorted_data_interface.cpp
  src/mongo/db/storage/key_string.cpp
  src/mongo/db/storage/record_store.cpp
  src/mongo/db/storage/recovery_unit.cpp
  src/mongo/db/storage/storage_background_tasks.cpp
  src/mongo/db/storage/write_unit_of_work.cpp
  src/mongo/db/update/modifier_nodes.cpp
  src/mongo/db/update/update_driver.cpp
  src/mongo/db/update/update_node.cpp
  src/mongo/rpc/message.cpp
  src/mongo/rpc/op_msg.cpp
  src/mongo/shell/shell_session.cpp
  src/mongo/transport/message_io.cpp
  src/mongo/transport/transport_server.cpp
  src/mongo/util/assert_util.cpp
  src/mongo/util/base64.cpp
  src/mongo/util/crc32c.cpp
  src/mongo/util/hex.cpp
  src/mongo/util/net/socket.cpp
  src/mongo/util/shared_buffer.cpp
  src/mongo/util/time_support.cpp
)
# Include root is src/, so includes look like the real MongoDB: #include "mongo/base/status.h".
target_include_directories(minimongo_core PUBLIC src)

find_package(Threads REQUIRED)
target_link_libraries(minimongo_core PUBLIC Threads::Threads)
if(WIN32)
  target_link_libraries(minimongo_core PUBLIC ws2_32)
endif()

if(MSVC)
  target_compile_options(minimongo_core PUBLIC /W4 /permissive- /utf-8)
else()
  target_compile_options(minimongo_core PUBLIC -Wall -Wextra -Wpedantic)
endif()

add_executable(mongod src/mongo/db/mongod_main.cpp)
target_link_libraries(mongod PRIVATE minimongo_core)

add_executable(mongo src/mongo/shell/shell_main.cpp)
target_link_libraries(mongo PRIVATE minimongo_core)

enable_testing()
add_subdirectory(tests)
