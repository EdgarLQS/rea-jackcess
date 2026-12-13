# ACE fixtures cover read-only parsing plus the table-wide write rejection for special columns.
add_executable(rea_jackcess_ace_read_tests ace_read_test.cpp)
target_link_libraries(rea_jackcess_ace_read_tests PRIVATE rea_jackcess::core)
foreach(ace_format IN ITEMS ace2007 ace2010 ace2019)
    if(ace_format STREQUAL "ace2007")
        set(ace_fixture "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/complex-data-v2007.accdb")
    elseif(ace_format STREQUAL "ace2010")
        set(ace_fixture "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/complex-data-v2010.accdb")
    else()
        set(ace_fixture "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/ext-date-v2019.accdb")
    endif()
    add_test(NAME ${ace_format}_read
        COMMAND rea_jackcess_ace_read_tests "${ace_fixture}" ${ace_format})
endforeach()
add_test(NAME ace2007_unsupported_complex
    COMMAND rea_jackcess_ace_read_tests
            "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/unsupported-fields-v2007.accdb" unsupported)
add_test(NAME ace2010_calculated_fields
    COMMAND rea_jackcess_ace_read_tests
            "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/calc-fields-v2010.accdb" ace2010_calc)

# ACE ordinary-table editing uses generated and existing upstream ACE samples; each test is skipped
# (return code 77) when its sample is absent.
rea_add_core_test_target(rea_jackcess_ace_write_tests ace_write_test.cpp)
foreach(ace_write_case IN ITEMS v2007 v2010 v2016 int64 v2019)
    if(ace_write_case STREQUAL "v2016")
        set(ace_write_fixture "${REA_JACKCESS_FIXTURE_DIR}/ace-v2016.accdb")
    elseif(ace_write_case STREQUAL "v2019")
        set(ace_write_fixture "${REA_JACKCESS_FIXTURE_DIR}/ace-v2019-plain.accdb")
    elseif(ace_write_case STREQUAL "v2010")
        set(ace_write_fixture
            "${CMAKE_CURRENT_SOURCE_DIR}/../test_data_only_read/upstream-jetdb/formPropTest.accdb")
    elseif(ace_write_case STREQUAL "v2007")
        set(ace_write_fixture
            "${CMAKE_CURRENT_SOURCE_DIR}/../test_data_only_read/upstream-jackcess-dotnet/dao-odd-names.accdb")
    else()
        set(ace_write_fixture
            "${CMAKE_CURRENT_SOURCE_DIR}/../test_data_only_read/upstream-jetdb/bigIntTestV2016.accdb")
    endif()
    add_test(NAME ace_write_${ace_write_case}
        COMMAND rea_jackcess_ace_write_tests "${ace_write_fixture}" ${ace_write_case})
    set_tests_properties(ace_write_${ace_write_case} PROPERTIES SKIP_RETURN_CODE 77)
endforeach()
foreach(ace_create_case IN ITEMS v2016 v2019)
    if(ace_create_case STREQUAL "v2016")
        set(ace_create_fixture "${REA_JACKCESS_FIXTURE_DIR}/ace-v2016.accdb")
    else()
        # An empty V2019 database; table creation has to extend its full MSysObjects page.
        set(ace_create_fixture
            "${CMAKE_CURRENT_SOURCE_DIR}/../test_data_only_read/upstream-jackcess-v2/empty2019.accdb")
    endif()
    add_test(NAME ace_create_${ace_create_case}
        COMMAND rea_jackcess_ace_write_tests "${ace_create_fixture}" create)
    set_tests_properties(ace_create_${ace_create_case} PROPERTIES SKIP_RETURN_CODE 77)
endforeach()
# Growing the ACE system catalog past one MSysObjects page: system index splits, then the
# owned-page maps promote to reference bitmaps. Each creation reopens the database.
foreach(ace_growth_case IN ITEMS "v2016:200:growth200" "v2016:600:growth"
                                "v2019:200:growth200" "v2019:600:growth")
    string(REPLACE ":" ";" ace_growth_parts "${ace_growth_case}")
    list(GET ace_growth_parts 0 ace_growth_version)
    list(GET ace_growth_parts 1 ace_growth_count)
    list(GET ace_growth_parts 2 ace_growth_profile)
    if(ace_growth_version STREQUAL "v2016")
        set(ace_growth_fixture "${REA_JACKCESS_FIXTURE_DIR}/ace-v2016.accdb")
    else()
        set(ace_growth_fixture
            "${CMAKE_CURRENT_SOURCE_DIR}/../test_data_only_read/upstream-jackcess-v2/empty2019.accdb")
    endif()
    add_test(NAME ace_catalog_growth_${ace_growth_version}_${ace_growth_count}
        COMMAND rea_jackcess_ace_write_tests "${ace_growth_fixture}" ${ace_growth_profile})
    set_tests_properties(ace_catalog_growth_${ace_growth_version}_${ace_growth_count}
        PROPERTIES SKIP_RETURN_CODE 77 LABELS "large" TIMEOUT 600)
endforeach()
add_test(NAME ace_extras_v2016
    COMMAND rea_jackcess_ace_write_tests "${REA_JACKCESS_FIXTURE_DIR}/ace-v2016.accdb" extras)
add_test(NAME ace_extras_v2019
    COMMAND rea_jackcess_ace_write_tests
        "${CMAKE_CURRENT_SOURCE_DIR}/../test_data_only_read/upstream-jackcess-v2/empty2019.accdb" extras)
add_test(NAME ace_props_v2019
    COMMAND rea_jackcess_ace_write_tests
        "${CMAKE_CURRENT_SOURCE_DIR}/../test_data_only_read/upstream-jetdb/extDateTestV2019.accdb" props)
# The V2010 sample uses a Japanese system collation whose index key bytes are not reproducible;
# saving its properties must be rejected without touching the file.
add_test(NAME ace_props_reject_v2010
    COMMAND rea_jackcess_ace_write_tests
        "${CMAKE_CURRENT_SOURCE_DIR}/../test_data_only_read/upstream-jetdb/formPropTest.accdb"
        props_reject)
add_test(NAME ace_reject_v2007
    COMMAND rea_jackcess_ace_write_tests
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/complex-data-v2007.accdb" reject)
set_tests_properties(ace_extras_v2016 ace_extras_v2019 ace_props_v2019 ace_props_reject_v2010
    ace_reject_v2007 PROPERTIES SKIP_RETURN_CODE 77)

rea_add_core_test_target(rea_jackcess_attachment_value_tests attachment_value_test.cpp)
add_test(NAME attachment_value COMMAND rea_jackcess_attachment_value_tests)
