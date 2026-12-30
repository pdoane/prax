# Installs the libraries, their public headers, and the CMake package that find_package(prax) reads. Each library is the
# target prax::<name>, and a component of the package by its name.

include(CMakePackageConfigHelpers)

set(PR_PACKAGE_DIR ${CMAKE_INSTALL_LIBDIR}/cmake/prax)

# The libraries of the engine, and the third-party libraries that the build compiled for them, which they link
# privately.
get_property(PR_LIBRARIES GLOBAL PROPERTY PR_LIBRARIES)
list(FILTER PR_LIBRARIES EXCLUDE REGEX "^freetype$")
install(TARGETS ${PR_LIBRARIES} EXPORT prax-targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    FILE_SET HEADERS DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
if (TARGET freetype)
    install(TARGETS freetype EXPORT prax-targets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
endif()
if (TARGET pr_core_mimalloc)
    install(TARGETS mimalloc-static EXPORT prax-targets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
endif()
install(EXPORT prax-targets NAMESPACE prax:: DESTINATION ${PR_PACKAGE_DIR})

# What the package needs of the system to link the libraries that this build made.
set(PR_PACKAGE_DEPENDENCIES "")
if (PR_TLS_OPENSSL)
    string(APPEND PR_PACKAGE_DEPENDENCIES "find_dependency(OpenSSL 3...<4)\n")
endif()
if (UNIX)
    string(APPEND PR_PACKAGE_DEPENDENCIES "find_dependency(Threads)\n")
endif()
get_property(PR_PKG_CONFIG_PACKAGES GLOBAL PROPERTY PR_PKG_CONFIG_PACKAGES)
if (PR_PKG_CONFIG_PACKAGES)
    string(APPEND PR_PACKAGE_DEPENDENCIES "find_dependency(PkgConfig)\n")
endif()
foreach (package IN LISTS PR_PKG_CONFIG_PACKAGES)
    string(REPLACE "=" ";" parts "${package}")
    list(GET parts 0 name)
    list(GET parts 1 modules)
    string(APPEND PR_PACKAGE_DEPENDENCIES
        "if (NOT TARGET PkgConfig::${name})\n    pkg_check_modules(${name} REQUIRED IMPORTED_TARGET GLOBAL ${modules})\nendif()\n")
endforeach()

set(PR_PACKAGE_INCLUDE_DIR ${CMAKE_INSTALL_INCLUDEDIR})
configure_package_config_file(${CMAKE_CURRENT_LIST_DIR}/prax-config.cmake.in
    ${PROJECT_BINARY_DIR}/prax-config.cmake INSTALL_DESTINATION ${PR_PACKAGE_DIR}
    PATH_VARS PR_PACKAGE_INCLUDE_DIR)
# Prax is before 1.0, so a minor version may change the API.
write_basic_package_version_file(${PROJECT_BINARY_DIR}/prax-config-version.cmake COMPATIBILITY SameMinorVersion)
install(FILES
    ${PROJECT_BINARY_DIR}/prax-config.cmake
    ${PROJECT_BINARY_DIR}/prax-config-version.cmake
    ${PROJECT_SOURCE_DIR}/cmake/pr_dependency.cmake
    ${PROJECT_SOURCE_DIR}/cmake/resources.cmake
    ${PROJECT_SOURCE_DIR}/cmake/shader_library.cmake
    ${PROJECT_SOURCE_DIR}/cmake/shader_reflect.cmake
    ${PROJECT_SOURCE_DIR}/cmake/slang.cmake
    ${PROJECT_SOURCE_DIR}/cmake/stage_resources.cmake
    ${PROJECT_SOURCE_DIR}/lib/font_bundle/font_bundle.cmake
    DESTINATION ${PR_PACKAGE_DIR})

# The shaders' side of lib/gpu's interface, which a shader includes beside the headers that its program does.
install(FILES ${PROJECT_SOURCE_DIR}/lib/gpu/include/pr/gpu.slang DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/pr)

install(FILES
    ${PROJECT_SOURCE_DIR}/LICENSE-MIT
    ${PROJECT_SOURCE_DIR}/LICENSE-APACHE
    ${PROJECT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md
    DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/prax)
