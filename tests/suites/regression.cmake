# Damaged copies of committed fixtures must fail explicitly, never silently.
rea_add_core_test_target(rea_jackcess_corrupt_read_tests corrupt_read_test.cpp)
foreach(corrupt_version v2007 v2010)
    add_test(NAME corrupt_read_${corrupt_version}
        COMMAND rea_jackcess_corrupt_read_tests
                "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/complex-data-${corrupt_version}.accdb")
endforeach()
# The generated Jet4 fixture adds a MEMO/OLE table; it is skipped until the generator ran.
add_test(NAME corrupt_read_jet4
    COMMAND rea_jackcess_corrupt_read_tests "${REA_JACKCESS_FIXTURE_DIR}/jet4-data-v2000.mdb")
set_tests_properties(corrupt_read_jet4 PROPERTIES SKIP_RETURN_CODE 77)

# A damaged long-value pointer must fail with table/column/page context.
rea_add_core_test_target(rea_jackcess_long_value_corrupt_tests long_value_corrupt_test.cpp)
add_test(NAME long_value_corrupt
    COMMAND rea_jackcess_long_value_corrupt_tests "${REA_JACKCESS_FIXTURE_DIR}/jet4-data-v2000.mdb")
set_tests_properties(long_value_corrupt PROPERTIES SKIP_RETURN_CODE 77)

# A parent row pointing at a flat-table row that does not exist yields no complex values.
rea_add_core_test_target(rea_jackcess_complex_link_corrupt_tests complex_link_corrupt_test.cpp)
add_test(NAME complex_link_corrupt
    COMMAND rea_jackcess_complex_link_corrupt_tests
            "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/complex-data-v2007.accdb")

# A read-only handle needs a caller-supplied page codec for encoded pages; the test scrambles a
# database it creates, so it needs no committed sample.
rea_add_core_test_target(rea_jackcess_page_codec_tests page_codec_test.cpp)
add_test(NAME page_codec COMMAND rea_jackcess_page_codec_tests)

# The same bytes must behave identically when opened from a buffer instead of a file.
rea_add_core_test_target(rea_jackcess_memory_open_tests memory_open_test.cpp)
add_test(NAME memory_open
    COMMAND rea_jackcess_memory_open_tests
            "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/complex-data-v2007.accdb"
            "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/fk-v2000.mdb")

# OLE streams over the generated Jet4 index fixture (LongValues carries a 9000-byte payload).
rea_add_core_test_target(rea_jackcess_ole_stream_tests ole_stream_test.cpp)
add_test(NAME ole_stream
    COMMAND rea_jackcess_ole_stream_tests "${REA_JACKCESS_FIXTURE_DIR}/jet4-index-v2000.mdb")
set_tests_properties(ole_stream PROPERTIES SKIP_RETURN_CODE 77)

if(EXISTS "${REA_JACKCESS_JET3_DIR}/common1V1997.mdb")
    rea_add_core_test_target(rea_jackcess_database_options_tests database_options_test.cpp)
    add_test(NAME database_options
        COMMAND rea_jackcess_database_options_tests "${REA_JACKCESS_JET3_DIR}/common1V1997.mdb")
    set_tests_properties(database_options PROPERTIES SKIP_RETURN_CODE 77)
endif()

# Object-name grammar fixtures written by the fixed JAR: orphan (Type=1, no catalog index) entries,
# unpaired surrogates in F_ names, case-folded and compatibility-equal names.
rea_add_core_test_target(rea_jackcess_name_grammar_tests name_grammar_test.cpp)
add_test(NAME name_grammar
    COMMAND rea_jackcess_name_grammar_tests
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/orphan-tables/name-grammar-v2000.mdb"
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/orphan-tables/name-grammar-v2003.mdb"
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/orphan-tables/name-grammar-v2016.accdb")
set_tests_properties(name_grammar PROPERTIES SKIP_RETURN_CODE 77)

# MSysObjects hides objects with flag 0x08; the test flips it on a copy of a generated fixture.
rea_add_core_test_target(rea_jackcess_hidden_table_tests hidden_table_test.cpp)
add_test(NAME hidden_table
    COMMAND rea_jackcess_hidden_table_tests "${REA_JACKCESS_FIXTURE_DIR}/jet4-data-v2000.mdb")
set_tests_properties(hidden_table PROPERTIES SKIP_RETURN_CODE 77)
