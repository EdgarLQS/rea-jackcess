install(TARGETS rea_jackcess
    EXPORT rea_jackcessTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    INCLUDES DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
)
if(REA_JACKCESS_BUILD_PGEO)
    install(TARGETS rea_jackcess_pgeo
        EXPORT rea_jackcessTargets
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
        INCLUDES DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
    )
endif()
if(REA_JACKCESS_BUILD_CLI)
    install(TARGETS rea_jackcess_cli RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()

install(DIRECTORY "${PROJECT_SOURCE_DIR}/include/rea_jackcess"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
)

set(rea_jackcess_cmake_dir "${CMAKE_INSTALL_LIBDIR}/cmake/rea_jackcess")
install(EXPORT rea_jackcessTargets
    FILE rea_jackcessTargets.cmake
    NAMESPACE rea_jackcess::
    DESTINATION "${rea_jackcess_cmake_dir}"
)
configure_package_config_file(
    "${PROJECT_SOURCE_DIR}/cmake/rea_jackcessConfig.cmake.in"
    "${PROJECT_BINARY_DIR}/rea_jackcessConfig.cmake"
    INSTALL_DESTINATION "${rea_jackcess_cmake_dir}"
)
write_basic_package_version_file(
    "${PROJECT_BINARY_DIR}/rea_jackcessConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}"
    COMPATIBILITY SameMajorVersion
)
install(FILES
    "${PROJECT_BINARY_DIR}/rea_jackcessConfig.cmake"
    "${PROJECT_BINARY_DIR}/rea_jackcessConfigVersion.cmake"
    DESTINATION "${rea_jackcess_cmake_dir}"
)

configure_file(
    "${PROJECT_SOURCE_DIR}/cmake/rea_jackcess.pc.in"
    "${PROJECT_BINARY_DIR}/rea_jackcess.pc"
    @ONLY
)
install(FILES "${PROJECT_BINARY_DIR}/rea_jackcess.pc"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/pkgconfig"
)

install(FILES LICENSE NOTICE README.md
    DESTINATION "${CMAKE_INSTALL_DOCDIR}"
)
