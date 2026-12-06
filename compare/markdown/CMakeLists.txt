# lib/markdown's HTML beside cmark-gfm's. cmark-gfm is built with the headers that its own build would configure.
pr_dependency_available(cmark_gfm)
set(COMPARE_CMARK_GFM_HEADERS ${CMAKE_CURRENT_BINARY_DIR}/cmark-gfm)
block(SCOPE_FOR VARIABLES)
    # Every compiler has stdbool.h, and where C makes bool a keyword, the header's fallback typedef does not compile.
    set(HAVE_STDBOOL_H 1)
    if (NOT MSVC)
        set(HAVE___BUILTIN_EXPECT 1)
        set(HAVE___ATTRIBUTE__ 1)
    endif()
    configure_file(${cmark_gfm_SOURCE_DIR}/src/config.h.in ${COMPARE_CMARK_GFM_HEADERS}/config.h)
    set(PROJECT_VERSION_MAJOR 0)
    set(PROJECT_VERSION_MINOR 29)
    set(PROJECT_VERSION_PATCH 0)
    set(PROJECT_VERSION_GFM 13)
    configure_file(${cmark_gfm_SOURCE_DIR}/src/cmark-gfm_version.h.in ${COMPARE_CMARK_GFM_HEADERS}/cmark-gfm_version.h)
endblock()
file(WRITE ${COMPARE_CMARK_GFM_HEADERS}/cmark-gfm_export.h
     "#ifndef CMARK_GFM_EXPORT_H\n#define CMARK_GFM_EXPORT_H\n#define CMARK_GFM_EXPORT\n#endif\n")
file(GLOB COMPARE_CMARK_GFM_SOURCES CONFIGURE_DEPENDS ${cmark_gfm_SOURCE_DIR}/src/*.c ${cmark_gfm_SOURCE_DIR}/extensions/*.c)
list(FILTER COMPARE_CMARK_GFM_SOURCES EXCLUDE REGEX "/main\\.c$")
add_library(cmark_gfm STATIC ${COMPARE_CMARK_GFM_SOURCES})
target_include_directories(cmark_gfm SYSTEM PUBLIC ${cmark_gfm_SOURCE_DIR}/src ${cmark_gfm_SOURCE_DIR}/extensions
                                                   ${COMPARE_CMARK_GFM_HEADERS})
compare_third_party(cmark_gfm)
compare_program(cmark_gfm_reference cmark_gfm_reference.cpp)
target_link_libraries(cmark_gfm_reference PRIVATE cmark_gfm prax::core_cpp)

# lib/markdown's side: the harness of Prax's CommonMark and GFM suites.
compare_program(markdown_spec ${PRAX_ROOT}/lib/markdown/tests/markdown_spec.cpp)
target_link_libraries(markdown_spec PRIVATE prax::markdown prax::core_cpp)
