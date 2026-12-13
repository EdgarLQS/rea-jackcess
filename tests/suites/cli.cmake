if(TARGET rea_jackcess_cli)
    add_test(NAME cli_help COMMAND rea_jackcess_cli --help)
    set_tests_properties(cli_help PROPERTIES PASS_REGULAR_EXPRESSION "Usage: rea-jackcess")

    add_test(NAME cli_version COMMAND rea_jackcess_cli --version)
    set_tests_properties(cli_version PROPERTIES PASS_REGULAR_EXPRESSION "rea-jackcess ${PROJECT_VERSION}")

    add_test(NAME cli_create_v2000
        COMMAND rea_jackcess_cli create "${CMAKE_CURRENT_BINARY_DIR}/cli-created-v2000.mdb" v2000)
    set_tests_properties(cli_create_v2000 PROPERTIES PASS_REGULAR_EXPRESSION "Created empty Jet4 V2000")

    add_test(NAME cli_create_v2003
        COMMAND rea_jackcess_cli create "${CMAKE_CURRENT_BINARY_DIR}/cli-created-v2003.mdb" v2003)
    set_tests_properties(cli_create_v2003 PROPERTIES PASS_REGULAR_EXPRESSION "Created empty Jet4 V2003")

    add_test(NAME cli_create_v2007
        COMMAND rea_jackcess_cli create "${CMAKE_CURRENT_BINARY_DIR}/cli-created-v2007.accdb" v2007)
    set_tests_properties(cli_create_v2007 PROPERTIES PASS_REGULAR_EXPRESSION "Created empty ACE V2007")

    add_test(NAME cli_create_v2010
        COMMAND rea_jackcess_cli create "${CMAKE_CURRENT_BINARY_DIR}/cli-created-v2010.accdb" v2010)
    set_tests_properties(cli_create_v2010 PROPERTIES PASS_REGULAR_EXPRESSION "Created empty ACE V2010")

    add_test(NAME cli_create_v2016
        COMMAND rea_jackcess_cli create "${CMAKE_CURRENT_BINARY_DIR}/cli-created-v2016.accdb" v2016)
    set_tests_properties(cli_create_v2016 PROPERTIES PASS_REGULAR_EXPRESSION "Created empty ACE V2016")

    add_test(NAME cli_create_v2019
        COMMAND rea_jackcess_cli create "${CMAKE_CURRENT_BINARY_DIR}/cli-created-v2019.accdb" v2019)
    set_tests_properties(cli_create_v2019 PROPERTIES PASS_REGULAR_EXPRESSION "Created empty ACE V2019")
endif()

if(TARGET rea_jackcess_cli)
    # The CLI export contract, including the optional --header flag after the file argument.
    add_executable(rea_jackcess_cli_csv_tests cli_csv_test.cpp)
    target_link_libraries(rea_jackcess_cli_csv_tests PRIVATE rea_jackcess::core)
    add_test(NAME cli_csv_export
        COMMAND rea_jackcess_cli_csv_tests
                "$<TARGET_FILE:rea_jackcess_cli>"
                "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/complex-data-v2007.accdb")
    set_tests_properties(cli_csv_export PROPERTIES SKIP_RETURN_CODE 77)
endif()
