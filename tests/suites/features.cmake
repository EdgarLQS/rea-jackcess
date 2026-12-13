# A calculated column ([DateNormal]) plus a sparse variable-column layout, on the upstream V2019
# sample (local-only; skips when absent).
add_executable(rea_jackcess_calculated_write_tests calculated_write_test.cpp)
target_link_libraries(rea_jackcess_calculated_write_tests PRIVATE rea_jackcess::core)
add_test(NAME calculated_write
    COMMAND rea_jackcess_calculated_write_tests
            "${PROJECT_SOURCE_DIR}/test_data_only_read/upstream-jetdb/extDateTestV2019.accdb")
set_tests_properties(calculated_write PROPERTIES SKIP_RETURN_CODE 77)

# ACE EXT_DATE_TIME / SHORT_DATE_TIME encoding round-trips.
rea_add_core_test_target(rea_jackcess_extended_date_tests extended_date_test.cpp)
add_test(NAME extended_date COMMAND rea_jackcess_extended_date_tests)

# Expression evaluator (operator precedence, NULL propagation, builtin functions).
rea_add_core_test_target(rea_jackcess_expression_tests expression_test.cpp)
add_test(NAME expression COMMAND rea_jackcess_expression_tests)

# Literal default values are evaluated on insert: text `&` concatenation and numeric literals.
add_executable(rea_jackcess_default_value_tests default_value_test.cpp)
target_link_libraries(rea_jackcess_default_value_tests PRIVATE rea_jackcess::core)
add_test(NAME default_value COMMAND rea_jackcess_default_value_tests)

# Table::add_complex_value appends a multi-value item to an ACE complex column's flat table.
add_executable(rea_jackcess_complex_write_tests complex_write_test.cpp)
target_link_libraries(rea_jackcess_complex_write_tests PRIVATE rea_jackcess::core)
add_test(NAME complex_write
    COMMAND rea_jackcess_complex_write_tests
            "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/complex-data-v2007.accdb")
set_tests_properties(complex_write PROPERTIES SKIP_RETURN_CODE 77)

# Database::create seeds ACE V2016/V2019 files from the pinned templates and creates tables.
add_executable(rea_jackcess_ace_create_tests ace_create_test.cpp)
target_link_libraries(rea_jackcess_ace_create_tests PRIVATE rea_jackcess::core)
add_test(NAME ace_create COMMAND rea_jackcess_ace_create_tests)

# Table::add_column appends a column to an existing definition; existing rows read it as NULL.
rea_add_core_test_target(rea_jackcess_add_column_tests add_column_test.cpp)
foreach(add_column_format v2000 v2003)
    add_test(NAME add_column_${add_column_format}
        COMMAND rea_jackcess_add_column_tests ${add_column_format} "${CMAKE_CURRENT_BINARY_DIR}")
endforeach()

# Cursor navigation, projection and filtering.
rea_add_core_test_target(rea_jackcess_cursor_tests cursor_test.cpp)
foreach(cursor_format v2000 v2003)
    add_test(NAME cursor_${cursor_format} COMMAND rea_jackcess_cursor_tests ${cursor_format})
endforeach()
