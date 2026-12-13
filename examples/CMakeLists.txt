cmake_minimum_required(VERSION 3.16)
project(rea_jackcess_examples LANGUAGES CXX)

find_package(rea_jackcess CONFIG REQUIRED)
foreach(example read_database create_database edit_table export_csv)
    add_executable(${example} ${example}/main.cpp)
    target_link_libraries(${example} PRIVATE rea_jackcess::core)
endforeach()
