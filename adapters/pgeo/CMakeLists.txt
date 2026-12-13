# Compile the adapter into the same binary. Preserve the existing consumer target.
target_sources(rea_jackcess PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/layer_reader.cpp")
add_library(rea_jackcess_pgeo INTERFACE)
add_library(rea_jackcess::pgeo ALIAS rea_jackcess_pgeo)
target_link_libraries(rea_jackcess_pgeo INTERFACE rea_jackcess::core)
set_target_properties(rea_jackcess_pgeo PROPERTIES EXPORT_NAME pgeo)
