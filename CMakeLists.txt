cmake_minimum_required(VERSION 3.16)
project(rea_jackcess VERSION 0.1.0 LANGUAGES CXX)

# Pin the declared standard so a newer compiler default (for example C++20 with char8_t
# `path::u8string()`) cannot change what the sources mean.
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(REA_JACKCESS_BUILD_CLI "Build the rea-jackcess command-line tool" ON)
option(REA_JACKCESS_BUILD_PGEO "Build the PGeo adapter library" ON)
option(REA_JACKCESS_BUILD_FUZZERS "Build the libFuzzer targets (requires Clang)" OFF)
option(REA_JACKCESS_INSTALL "Install libraries, headers, CMake package files and the CLI" ON)

find_package(ZLIB REQUIRED)

add_subdirectory(src)
if(REA_JACKCESS_BUILD_PGEO)
    add_subdirectory(adapters/pgeo)
endif()

if(REA_JACKCESS_BUILD_CLI)
    add_executable(rea_jackcess_cli tools/cli/main.cpp)
    target_sources(rea_jackcess_cli PRIVATE tools/cli/canonical_json.cpp)
    set_target_properties(rea_jackcess_cli PROPERTIES OUTPUT_NAME rea-jackcess CXX_EXTENSIONS OFF)
    target_include_directories(rea_jackcess_cli PRIVATE "${PROJECT_SOURCE_DIR}/src")
    target_link_libraries(rea_jackcess_cli PRIVATE rea_jackcess::core)
endif()

include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()

if(REA_JACKCESS_BUILD_FUZZERS)
    add_subdirectory(fuzz)
endif()

if(REA_JACKCESS_INSTALL)
    include(cmake/Install.cmake)
endif()
