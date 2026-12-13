# The composite-index fixtures follow the same generated-on-demand rule.
rea_add_core_test_target(rea_jackcess_jet4_index_read_tests jet4_index_read_test.cpp)
foreach(jet4_index_fixture v2000 v2003)
    add_test(NAME jet4_index_read_${jet4_index_fixture}
        COMMAND rea_jackcess_jet4_index_read_tests
                "${REA_JACKCESS_FIXTURE_DIR}/jet4-index-${jet4_index_fixture}.mdb")
    set_tests_properties(jet4_index_read_${jet4_index_fixture} PROPERTIES SKIP_RETURN_CODE 77)
endforeach()

# ACE V2016 and the extra V2019 sample follow the same generated-on-demand rule.
rea_add_core_test_target(rea_jackcess_ace_extra_read_tests ace_extra_read_test.cpp)
foreach(ace_extra_version v2016 v2019)
    add_test(NAME ace_extra_read_${ace_extra_version}
        COMMAND rea_jackcess_ace_extra_read_tests
                "${REA_JACKCESS_FIXTURE_DIR}/ace-${ace_extra_version}.accdb" ${ace_extra_version})
    set_tests_properties(ace_extra_read_${ace_extra_version} PROPERTIES SKIP_RETURN_CODE 77)
endforeach()

# Linked-table catalog samples (one ODBC link, one file link) from the upstream 5.2.0 V2007
# resources; only available on machines that carry a Jackcess checkout.
set(REA_JACKCESS_V2007_DIR "$ENV{HOME}/Documents/GitHub/jackcess/src/test/resources/data/V2007"
    CACHE PATH "Directory holding the upstream V2007 samples")
if(EXISTS "${REA_JACKCESS_V2007_DIR}/linkedOdbcV2007.accdb")
    add_executable(rea_jackcess_linked_odbc_tests linked_odbc_test.cpp)
    target_link_libraries(rea_jackcess_linked_odbc_tests PRIVATE rea_jackcess::core)
    add_test(NAME linked_catalog
        COMMAND rea_jackcess_linked_odbc_tests
                "${REA_JACKCESS_V2007_DIR}/linkedOdbcV2007.accdb"
                "${REA_JACKCESS_V2007_DIR}/linkedV2007.accdb")
    set_tests_properties(linked_catalog PROPERTIES SKIP_RETURN_CODE 77)
endif()

# Jet3 support is staged; the upstream 5.2.0 test resources are only available on machines that
# carry a Jackcess checkout. Point REA_JACKCESS_JET3_DIR at its V1997 directory to run the check.
set(REA_JACKCESS_JET3_DIR "$ENV{HOME}/Documents/GitHub/jackcess/src/test/resources/data/V1997"
    CACHE PATH "Directory holding the upstream V1997 samples")
if(EXISTS "${REA_JACKCESS_JET3_DIR}/common1V1997.mdb")
    rea_add_core_test_target(rea_jackcess_jet3_read_tests jet3_read_test.cpp)
    add_test(NAME jet3_read
        COMMAND rea_jackcess_jet3_read_tests "${REA_JACKCESS_JET3_DIR}/common1V1997.mdb")
    set_tests_properties(jet3_read PROPERTIES SKIP_RETURN_CODE 77)
endif()

# Jet3 column definitions are parsed from the table-definition pages directly, before the
# catalog and row stages land.
if(EXISTS "${REA_JACKCESS_JET3_DIR}/common1V1997.mdb")
    rea_add_core_test_target(rea_jackcess_jet3_definition_tests jet3_table_definition_test.cpp)
    add_test(NAME jet3_table_definition
        COMMAND rea_jackcess_jet3_definition_tests "${REA_JACKCESS_JET3_DIR}/common1V1997.mdb")
    set_tests_properties(jet3_table_definition PROPERTIES SKIP_RETURN_CODE 77)
endif()

if(EXISTS "${REA_JACKCESS_JET3_DIR}/indexV1997.mdb")
    rea_add_core_test_target(rea_jackcess_jet3_index_tests jet3_index_read_test.cpp)
    add_test(NAME jet3_index_read
        COMMAND rea_jackcess_jet3_index_tests "${REA_JACKCESS_JET3_DIR}/indexV1997.mdb")
    set_tests_properties(jet3_index_read PROPERTIES SKIP_RETURN_CODE 77)
endif()

if(EXISTS "${REA_JACKCESS_JET3_DIR}/queryV1997.mdb")
    rea_add_core_test_target(rea_jackcess_jet3_query_tests jet3_query_read_test.cpp)
    add_test(NAME jet3_query_read
        COMMAND rea_jackcess_jet3_query_tests "${REA_JACKCESS_JET3_DIR}/queryV1997.mdb")
    set_tests_properties(jet3_query_read PROPERTIES SKIP_RETURN_CODE 77)
endif()

# The Jet3 code-page tables replay Java NIO; the Jet3 sample exercises the open-path overrides.
rea_add_core_test_target(rea_jackcess_code_page_tests code_page_test.cpp)
add_test(NAME code_page COMMAND rea_jackcess_code_page_tests
    "${REA_JACKCESS_JET3_DIR}/common1V1997.mdb")
set_tests_properties(code_page PROPERTIES SKIP_RETURN_CODE 77)

# Real Access 97 databases in code pages 932 and 936, downloaded from public corpora and kept out
# of version control. The test skips when the files are absent (for example on CI).
set(REA_JACKCESS_UPSTREAM_JETDB_DIR
    "${PROJECT_SOURCE_DIR}/test_data_only_read/upstream-jetdb" CACHE PATH
    "Directory holding the public jetdb V1997 Japanese sample")
set(REA_JACKCESS_UPSTREAM_UCANACCESS_DIR
    "${PROJECT_SOURCE_DIR}/test_data_only_read/upstream-ucanaccess-v2" CACHE PATH
    "Directory holding the public UCanAccess GBK sample")
rea_add_core_test_target(rea_jackcess_jet3_codepage_sample_tests jet3_codepage_sample_test.cpp)
add_test(NAME jet3_codepage_932
    COMMAND rea_jackcess_jet3_codepage_sample_tests 932
            "${REA_JACKCESS_UPSTREAM_JETDB_DIR}/japaneseTestV1997.mdb")
add_test(NAME jet3_codepage_936
    COMMAND rea_jackcess_jet3_codepage_sample_tests 936
            "${REA_JACKCESS_UPSTREAM_UCANACCESS_DIR}/charsetGBK.mdb")
set_tests_properties(jet3_codepage_932 jet3_codepage_936 PROPERTIES SKIP_RETURN_CODE 77)
