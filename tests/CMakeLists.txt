function(minimongo_unit_test name)
  add_executable(${name} ${name}.cpp)
  target_link_libraries(${name} PRIVATE minimongo_core)
  add_test(NAME ${name} COMMAND ${name})
endfunction()

minimongo_unit_test(test_status)
minimongo_unit_test(test_assert_util)
minimongo_unit_test(test_data_view)
minimongo_unit_test(test_bufbuilder)
minimongo_unit_test(test_bsonobjbuilder)
minimongo_unit_test(test_bsonelement)
minimongo_unit_test(test_bsonobj)
minimongo_unit_test(test_bson_validate)
minimongo_unit_test(test_encoding)
minimongo_unit_test(test_oid)
minimongo_unit_test(test_json)
minimongo_unit_test(test_json_generator)
minimongo_unit_test(test_bson_compare)
minimongo_unit_test(test_field_ref)
minimongo_unit_test(test_dotted_path)
minimongo_unit_test(test_recovery_unit)
minimongo_unit_test(test_record_store)
minimongo_unit_test(test_namespace_string)
minimongo_unit_test(test_catalog)
minimongo_unit_test(test_shell_session)
minimongo_unit_test(test_matcher_path)
minimongo_unit_test(test_expression_parser)
minimongo_unit_test(test_matcher)
minimongo_unit_test(test_projection)
minimongo_unit_test(test_query_parsing)
minimongo_unit_test(test_plan_stages)
minimongo_unit_test(test_find_cursor)
minimongo_unit_test(test_update_driver)
minimongo_unit_test(test_write_ops)
minimongo_unit_test(test_key_string)
minimongo_unit_test(test_sorted_data_interface)
minimongo_unit_test(test_btree_key_generator)
minimongo_unit_test(test_index_catalog)
minimongo_unit_test(test_index_bounds)
minimongo_unit_test(test_query_planner)
minimongo_unit_test(test_expression)
minimongo_unit_test(test_pipeline)
minimongo_unit_test(test_commands)

# mongod smoke tests.
add_test(NAME mongod_version COMMAND mongod --version)
set_tests_properties(mongod_version PROPERTIES
  PASS_REGULAR_EXPRESSION "db version v0\\.13\\.0 \\(mini-mongo step 13\\)")

add_test(NAME shell_version COMMAND mongo --version)
set_tests_properties(shell_version PROPERTIES
  PASS_REGULAR_EXPRESSION "MongoDB shell version v0\\.13\\.0 \\(mini-mongo step 13\\)")

add_test(NAME shell_eval COMMAND mongo
  --eval "db.users.insertOne({_id: 1, name: 'Alice'})"
  --eval "db.users.find()")
set_tests_properties(shell_eval PROPERTIES
  PASS_REGULAR_EXPRESSION "{ _id: 1, name: \"Alice\" }")

add_test(NAME mongod_bad_option COMMAND mongod --no-such-option)
set_tests_properties(mongod_bad_option PROPERTIES
  PASS_REGULAR_EXPRESSION "Error: BadValue: unrecognised option: --no-such-option")
