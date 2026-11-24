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
if (TARGET pr_quickjs)
    string(APPEND PR_PACKAGE_DEPENDENCIES "find_dependency(Threads)\n")
endif()

configure_package_config_file(${CMAKE_CURRENT_LIST_DIR}/prax-config.cmake.in
    ${PROJECT_BINARY_DIR}/prax-config.cmake INSTALL_DESTINATION ${PR_PACKAGE_DIR}
    PATH_VARS CMAKE_INSTALL_INCLUDEDIR CMAKE_INSTALL_DATADIR)
# Prax is before 1.0, so a minor version may change the API.
write_basic_package_version_file(${PROJECT_BINARY_DIR}/prax-config-version.cmake COMPATIBILITY SameMinorVersion)
install(FILES
    ${PROJECT_BINARY_DIR}/prax-config.cmake
    ${PROJECT_BINARY_DIR}/prax-config-version.cmake
    ${PROJECT_SOURCE_DIR}/cmake/pr_dependency.cmake
    ${PROJECT_SOURCE_DIR}/cmake/slang.cmake
    ${PROJECT_SOURCE_DIR}/cmake/shader_library.cmake
    ${PROJECT_SOURCE_DIR}/cmake/shader_reflect.cmake
    ${PROJECT_SOURCE_DIR}/lib/font_bundle/font_bundle.cmake
    ${PROJECT_SOURCE_DIR}/lib/render/render_shaders.cmake
    ${PROJECT_SOURCE_DIR}/lib/render/render_shaders_check.cmake
    ${PROJECT_SOURCE_DIR}/lib/render/render_pass_shaders.cmake
    ${PROJECT_SOURCE_DIR}/lib/render_forward/render_forward_shaders.cmake
    ${PROJECT_SOURCE_DIR}/lib/render_visbuffer/render_visbuffer_shaders.cmake
    ${PROJECT_SOURCE_DIR}/lib/render_gbuffer/render_gbuffer_shaders.cmake
    ${PROJECT_SOURCE_DIR}/lib/render_trace/render_trace_shaders.cmake
    ${PROJECT_SOURCE_DIR}/lib/render_pathtrace/render_pathtrace_shaders.cmake
    DESTINATION ${PR_PACKAGE_DIR})

# The sources of the frame renderers' passes that a consumer's shader set compiles with (pr_render_forward_shaders,
# pr_render_visbuffer_shaders, pr_render_gbuffer_shaders), which include each other by their names.
install(FILES
    ${PROJECT_SOURCE_DIR}/lib/render_forward/src/render_forward_depth_mask.slang
    ${PROJECT_SOURCE_DIR}/lib/render_forward/src/render_forward_frame.slang
    ${PROJECT_SOURCE_DIR}/lib/render_forward/src/render_forward_surfaces.slang
    ${PROJECT_SOURCE_DIR}/lib/render_forward/src/render_forward_uniforms.h
    DESTINATION ${CMAKE_INSTALL_DATADIR}/prax/shaders/render_forward/src)
install(FILES
    ${PROJECT_SOURCE_DIR}/lib/render_visbuffer/src/render_visbuffer_depth_mask.slang
    ${PROJECT_SOURCE_DIR}/lib/render_visbuffer/src/render_visbuffer_frame.slang
    ${PROJECT_SOURCE_DIR}/lib/render_visbuffer/src/render_visbuffer_surfaces.slang
    ${PROJECT_SOURCE_DIR}/lib/render_visbuffer/src/render_visbuffer_uniforms.h
    ${PROJECT_SOURCE_DIR}/lib/render_visbuffer/src/render_visbuffer_visibility.slang
    DESTINATION ${CMAKE_INSTALL_DATADIR}/prax/shaders/render_visbuffer/src)
install(FILES
    ${PROJECT_SOURCE_DIR}/lib/render_gbuffer/src/render_gbuffer_compact.slang
    ${PROJECT_SOURCE_DIR}/lib/render_gbuffer/src/render_gbuffer_depth_mask.slang
    ${PROJECT_SOURCE_DIR}/lib/render_gbuffer/src/render_gbuffer_frame.slang
    ${PROJECT_SOURCE_DIR}/lib/render_gbuffer/src/render_gbuffer_geometry.slang
    ${PROJECT_SOURCE_DIR}/lib/render_gbuffer/src/render_gbuffer_light.slang
    ${PROJECT_SOURCE_DIR}/lib/render_gbuffer/src/render_gbuffer_surfaces.slang
    ${PROJECT_SOURCE_DIR}/lib/render_gbuffer/src/render_gbuffer_uniforms.h
    ${PROJECT_SOURCE_DIR}/lib/render_gbuffer/src/render_gbuffer_wide.slang
    DESTINATION ${CMAKE_INSTALL_DATADIR}/prax/shaders/render_gbuffer/src)
install(FILES
    ${PROJECT_SOURCE_DIR}/lib/render/src/render_probe_trace.slang
    ${PROJECT_SOURCE_DIR}/lib/render/src/render_probe_uniforms.h
    DESTINATION ${CMAKE_INSTALL_DATADIR}/prax/shaders/render/src)
install(FILES
    ${PROJECT_SOURCE_DIR}/lib/render_trace/src/render_trace_shade.slang
    ${PROJECT_SOURCE_DIR}/lib/render_trace/src/render_trace_uniforms.h
    DESTINATION ${CMAKE_INSTALL_DATADIR}/prax/shaders/render_trace/src)
install(FILES
    ${PROJECT_SOURCE_DIR}/lib/render_pathtrace/src/render_pathtrace_trace.slang
    ${PROJECT_SOURCE_DIR}/lib/render_pathtrace/src/render_pathtrace_uniforms.h
    DESTINATION ${CMAKE_INSTALL_DATADIR}/prax/shaders/render_pathtrace/src)
# The contract of a layout of the G-buffer, beside the sources of the passes that include it.
install(FILES ${PROJECT_SOURCE_DIR}/lib/render_gbuffer/include/pr/render_gbuffer.slang
    DESTINATION ${CMAKE_INSTALL_DATADIR}/prax/shaders/render_gbuffer/include/pr)

install(FILES
    ${PROJECT_SOURCE_DIR}/LICENSE-MIT
    ${PROJECT_SOURCE_DIR}/LICENSE-APACHE
    ${PROJECT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md
    DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/prax)
