# Keep the core sample regression independent of the optional PGeo adapter.
set(REA_JACKCESS_PGEO_SAMPLE "${PROJECT_SOURCE_DIR}/test_data_only_read/test_mdb.mdb")
if(EXISTS "${REA_JACKCESS_PGEO_SAMPLE}")
    rea_add_core_test_target(rea_jackcess_real_sample_tests real_sample_test.cpp)
    add_test(NAME real_sample
        COMMAND rea_jackcess_real_sample_tests "${REA_JACKCESS_PGEO_SAMPLE}")
endif()

if(TARGET rea_jackcess_pgeo AND EXISTS "${REA_JACKCESS_PGEO_SAMPLE}")
    # Cloning the real PGeo sample: the copy must reproduce the full layer list.
    add_executable(rea_jackcess_pgeo_clone_tests pgeo_clone_test.cpp)
    target_link_libraries(rea_jackcess_pgeo_clone_tests PRIVATE rea_jackcess::pgeo)
    target_include_directories(rea_jackcess_pgeo_clone_tests PRIVATE "${PROJECT_SOURCE_DIR}/src")
    add_test(NAME pgeo_clone
        COMMAND rea_jackcess_pgeo_clone_tests "${REA_JACKCESS_PGEO_SAMPLE}")
endif()

# Local-only Access-generated copies of the PGeo sample. They are gitignored, so a clean checkout
# and CI simply do not register these cases. Point the cache variable at another directory to use
# copies kept elsewhere.
set(REA_JACKCESS_ACCESS_SAMPLE_DIR "${PROJECT_SOURCE_DIR}/test_data_only_read" CACHE PATH
    "Directory containing local-only Access-generated PGeo sample copies")
rea_add_core_test_target(rea_jackcess_access_version_tests access_version_read_test.cpp)
foreach(access_sample "test_mdb_2000.mdb:v2000" "test_mdb_2003.mdb:v2003" "test_mdb_2003.accdb:v2007")
    string(REPLACE ":" ";" access_parts "${access_sample}")
    list(GET access_parts 0 access_file)
    list(GET access_parts 1 access_format)
    if(EXISTS "${REA_JACKCESS_ACCESS_SAMPLE_DIR}/${access_file}")
        add_test(NAME access_version_${access_format}
            COMMAND rea_jackcess_access_version_tests
                    "${REA_JACKCESS_ACCESS_SAMPLE_DIR}/${access_file}" ${access_format})
    endif()
endforeach()
