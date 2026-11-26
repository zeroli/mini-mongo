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

# mongod smoke tests.
add_test(NAME mongod_version COMMAND mongod --version)
set_tests_properties(mongod_version PROPERTIES
  PASS_REGULAR_EXPRESSION "db version v0\\.5\\.0 \\(mini-mongo step 5\\)")

add_test(NAME mongod_bad_option COMMAND mongod --no-such-option)
set_tests_properties(mongod_bad_option PROPERTIES
  PASS_REGULAR_EXPRESSION "Error: BadValue: unrecognised option: --no-such-option")
