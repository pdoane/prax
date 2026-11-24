# Core: the platform, the foundation types, and the toolkit that every implementation is written with.
pr_library(core INCLUDE include
    src/assert.cpp
    src/base64.cpp
    src/blob.cpp
    src/checksum.cpp
    src/environment.cpp
    src/resource.cpp
    src/file.cpp
    src/float.cpp
    src/float_convert.cpp
    src/integer.cpp
    src/memory.cpp
    src/mutex.cpp
    src/notifier.cpp
    src/pixels.cpp
    src/random.cpp
    src/status.cpp
    src/string_ops.cpp
    src/raw_string.cpp
    src/sha1.cpp
    src/text_buffer.cpp
    src/thread.cpp
    src/time.cpp
    src/date_time.cpp
    src/utf8.cpp
    src/vec.cpp
    src/vmem.cpp
    src/xxh64.cpp
)
# Every implementation includes internal headers by their path under lib, as "<module>/src/<name>.h".
target_include_directories(pr_core PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/lib>)
# Core's sources use the header-only parts of its C++ layer, which links core in turn.
target_include_directories(pr_core PRIVATE cpp/include)
# Allocations are counted in every build except the one the benchmarks measure. The tests of code that frees memory read
# the counts.
target_compile_definitions(pr_core PRIVATE $<$<NOT:$<CONFIG:Release>>:PR_ALLOC_COUNT>)

# The platform's build configuration (docs/platform.md). Every target that builds on core sees it.
if (PR_USER_CONFIG)
    target_compile_definitions(pr_core PUBLIC "PR_USER_CONFIG=\"${PR_USER_CONFIG}\"")
endif()
if (PR_ASSERTIONS)
    target_compile_definitions(pr_core PUBLIC PR_ASSERTIONS=1)
endif()
if (PR_PLATFORM_MIMALLOC)
    target_compile_definitions(pr_core PUBLIC PR_PLATFORM_MIMALLOC)
endif()
if (NOT PR_PLATFORM_THREADS)
    target_compile_definitions(pr_core PUBLIC PR_PLATFORM_NO_THREADS)
endif()

# The platform's backends (docs/platform.md), which core builds in: the C library's memory, and the no_threads family, on
# every target, mimalloc if the build chooses it, and the families of the target for the other groups. A configuration
# that binds a group may forward to them.
target_sources(pr_core PRIVATE
    backends/libc/src/core_libc.cpp
    backends/no_threads/src/core_no_threads_thread.cpp
)
pr_headers(pr_core PUBLIC backends/libc/include)
pr_headers(pr_core PUBLIC backends/no_threads/include)

# mimalloc replaces nothing, because the library reaches it only through the platform.
if (PR_PLATFORM_MIMALLOC OR PR_DEVELOP)
    set(MI_OVERRIDE OFF CACHE BOOL "" FORCE)
    set(MI_BUILD_SHARED OFF CACHE BOOL "" FORCE)
    set(MI_BUILD_OBJECT OFF CACHE BOOL "" FORCE)
    set(MI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    # A Debug build keeps mimalloc's assertions and its fill of freed memory, so a read of freed memory fails loudly.
    # It is still optimized and built without the internal checks, because every allocation passes through it,
    # including the runtime's. Every other build turns the checks off. Both are forced, because the setting is cached:
    # a directory configured once as Debug would keep the checks otherwise.
    if (CMAKE_BUILD_TYPE STREQUAL "Debug")
        set(MI_DEBUG ON CACHE STRING "" FORCE)
    else()
        set(MI_DEBUG OFF CACHE STRING "" FORCE)
    endif()
    pr_dependency_available(mimalloc)
    pr_third_party_directory(${mimalloc_SOURCE_DIR})
    # Its WebAssembly primitives call getentropy, which the C library declares only for a source that asks for more than
    # ISO C. They take their memory from emmalloc, which a program that links mimalloc then allocates from.
    if (EMSCRIPTEN)
        target_compile_definitions(mimalloc-static PRIVATE _DEFAULT_SOURCE)
        target_link_options(mimalloc-static INTERFACE -sMALLOC=emmalloc)
    endif()
    # MSVC refuses to optimize a Debug build's runtime checks, so mimalloc stays unoptimized there.
    if (CMAKE_BUILD_TYPE STREQUAL "Debug" AND NOT MSVC)
        target_compile_options(mimalloc-static PRIVATE -O2)
    endif()

    target_sources(pr_core PRIVATE backends/mimalloc/src/core_mimalloc.cpp)
    pr_headers(pr_core PUBLIC backends/mimalloc/include)
    target_link_libraries(pr_core PRIVATE mimalloc-static)
endif()

# Core's helpers for one platform (docs/platform.md), which it builds and exposes on that platform only.
if (WIN32)
    target_sources(pr_core PRIVATE platform/windows/src/windows_string.cpp)
    pr_headers(pr_core PUBLIC platform/windows/include)
elseif (EMSCRIPTEN)
    pr_js_library(pr_core platform/web/src/web_string.js)
elseif (APPLE)
    target_sources(pr_core PRIVATE platform/apple/src/apple_string.mm)
    set_source_files_properties(platform/apple/src/apple_string.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    pr_headers(pr_core PUBLIC platform/apple/include)
    target_link_libraries(pr_core PUBLIC "-framework Foundation")
endif()
if (UNIX)
    target_sources(pr_core PRIVATE platform/posix/src/posix_string.cpp)
    pr_headers(pr_core PUBLIC platform/posix/include)
endif()

# The Windows family serves the groups other than memory on Windows, and the POSIX family on the Unix-like targets,
# except the clocks and the resources of Apple's targets, which the Apple family serves, and the resources of the web,
# which the web family serves. Another target has no family for them.
if (WIN32)
    target_sources(pr_core PRIVATE
        backends/windows/src/core_windows_environment.cpp
        backends/windows/src/core_windows_fail.cpp
        backends/windows/src/core_windows_file.cpp
        backends/windows/src/core_windows_random.cpp
        backends/shared/src/core_shared_resource.cpp
        backends/windows/src/core_windows_resource.cpp
        backends/windows/src/core_windows_thread.cpp
        backends/windows/src/core_windows_time.cpp
        backends/windows/src/core_windows_vmem.cpp
    )
    pr_headers(pr_core PUBLIC backends/windows/include)
    # BCryptGenRandom, which the random bytes read.
    target_link_libraries(pr_core PRIVATE bcrypt)
elseif (UNIX)
    target_sources(pr_core PRIVATE
        backends/posix/src/core_posix_environment.cpp
        backends/posix/src/core_posix_fail.cpp
        backends/posix/src/core_posix_file.cpp
        backends/posix/src/core_posix_random.cpp
        backends/posix/src/core_posix_thread.cpp
        backends/posix/src/core_posix_time.cpp
        backends/posix/src/core_posix_vmem.cpp
    )
    pr_headers(pr_core PUBLIC backends/posix/include)
    # Apple's targets and the web keep resources where families of their own find them.
    if (NOT APPLE AND NOT EMSCRIPTEN)
        target_sources(pr_core PRIVATE
            backends/posix/src/core_posix_resource.cpp
            backends/shared/src/core_shared_resource.cpp
        )
    endif()
endif()
if (APPLE)
    target_sources(pr_core PRIVATE
        backends/apple/src/core_apple_resource.mm
        backends/apple/src/core_apple_time.cpp
        backends/shared/src/core_shared_resource.cpp
    )
    set_source_files_properties(backends/apple/src/core_apple_resource.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    pr_headers(pr_core PUBLIC backends/apple/include)
elseif (EMSCRIPTEN)
    target_sources(pr_core PRIVATE
        backends/shared/src/core_shared_resource.cpp
        backends/web/src/core_web_resource.cpp
    )
    pr_headers(pr_core PUBLIC backends/web/include)
    pr_js_library(pr_core backends/web/src/core_web_resource.js)
endif()
# The C++ conveniences of the C headers, such as PrStringView's conversions, are C++20.
target_compile_features(pr_core PUBLIC cxx_std_20)

# Core's C++ layer: the toolkit that every library's implementation is written with, and the C++ side of the platform.
pr_library(core_cpp INCLUDE cpp/include
    cpp/src/arena.cpp
    cpp/src/atom_table.cpp
    cpp/src/format.cpp
    cpp/src/hash_index.cpp
    cpp/src/number_list.cpp
    cpp/src/writer.cpp
)
target_link_libraries(pr_core_cpp PUBLIC prax::core)

# QuickJS, built from its sources as its own build builds them: what the QuickJS layers run JavaScript with. It is C11
# with GNU extensions, and other compilers than MSVC read a plain char as unsigned.
if (PR_JS)
    pr_dependency_available(quickjs)
    add_library(pr_quickjs STATIC
        ${quickjs_SOURCE_DIR}/dtoa.c
        ${quickjs_SOURCE_DIR}/libregexp.c
        ${quickjs_SOURCE_DIR}/libunicode.c
        ${quickjs_SOURCE_DIR}/quickjs.c
    )
    add_library(prax::quickjs ALIAS pr_quickjs)
    # Its header is a system's, so that the warnings of every compiler stay on the engine's own code.
    set_target_properties(pr_quickjs PROPERTIES EXPORT_NAME quickjs C_STANDARD 11 C_EXTENSIONS ON
                                                C_VISIBILITY_PRESET hidden SYSTEM ON)
    target_sources(pr_quickjs PUBLIC FILE_SET HEADERS BASE_DIRS ${quickjs_SOURCE_DIR}
                                     FILES ${quickjs_SOURCE_DIR}/quickjs.h ${quickjs_SOURCE_DIR}/quickjs-atom.h)
    target_compile_definitions(pr_quickjs PRIVATE _GNU_SOURCE $<$<PLATFORM_ID:Windows>:WIN32_LEAN_AND_MEAN>)
    target_compile_options(pr_quickjs PRIVATE $<IF:$<C_COMPILER_ID:MSVC>,/experimental:c11atomics,-funsigned-char>)
    find_package(Threads REQUIRED)
    target_link_libraries(pr_quickjs PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
    find_library(PR_LIBM m)
    if (PR_LIBM)
        target_link_libraries(pr_quickjs PRIVATE m)
    endif()
    pr_third_party(pr_quickjs)
    set_property(GLOBAL APPEND PROPERTY PR_LIBRARIES pr_quickjs)

    # Core's QuickJS C++ layer, which makes native handles into JS objects: the toolkit that the QuickJS layers are
    # written with.
    pr_library(core_quickjs_cpp INCLUDE quickjs_cpp/include
        quickjs_cpp/src/quickjs_binding.cpp
        quickjs_cpp/src/quickjs_callback.cpp
    )
    target_link_libraries(pr_core_quickjs_cpp PUBLIC prax::core prax::core_cpp prax::quickjs)
endif()

if (PR_DEVELOP)
    pr_module_tests(core
        tests/test_base64.cpp
        tests/test_blob.cpp
        tests/test_byte_view.cpp
        tests/test_checksum.cpp
        tests/test_core_c.c
        tests/test_file.cpp
        tests/test_float.cpp
        tests/test_float16.cpp
        tests/test_hash.cpp
        tests/test_integer.cpp
        tests/test_notifier.cpp
        tests/test_pixels.cpp
        tests/test_platform.cpp
        tests/test_environment.cpp
        tests/test_random.cpp
        tests/test_resource.cpp
        tests/test_raw_string.cpp
        tests/test_sha1.cpp
        tests/test_string_ops.cpp
        tests/test_string_view.cpp
        tests/test_thread.cpp
        tests/test_date_time.cpp
        tests/test_utf8.cpp
        tests/test_vec.cpp
        tests/test_xxh64.cpp
    )
    target_compile_definitions(core_tests PRIVATE PR_CORE_TEST_DIR="${CMAKE_CURRENT_BINARY_DIR}/core_tests_files")
    pr_resources(core_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures@fixtures)
    if (WIN32)
        target_sources(core_tests PRIVATE
            backends/windows/tests/test_core_windows_file.cpp
            platform/windows/tests/test_windows_string.cpp
        )
    elseif (APPLE)
        target_sources(core_tests PRIVATE platform/apple/tests/test_apple_string.mm)
        set_source_files_properties(platform/apple/tests/test_apple_string.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    endif()
    if (UNIX)
        target_sources(core_tests PRIVATE platform/posix/tests/test_posix_string.cpp)
    endif()
    if (EMSCRIPTEN)
        target_sources(core_tests PRIVATE platform/web/tests/test_web_string.cpp)
        set(test_web_string ${CMAKE_CURRENT_SOURCE_DIR}/platform/web/tests/test_web_string.js)
        target_link_options(core_tests PRIVATE "SHELL:--js-library ${test_web_string}")
        set_property(TARGET core_tests APPEND PROPERTY LINK_DEPENDS ${test_web_string})
    endif()

    pr_module_tests(core_cpp
        cpp/tests/test_raw_array.cpp
        cpp/tests/test_array.cpp
        cpp/tests/test_arena.cpp
        cpp/tests/test_atom_table.cpp
        cpp/tests/test_bitset.cpp
        cpp/tests/test_format.cpp
        cpp/tests/test_function.cpp
        cpp/tests/test_hash_index.cpp
        cpp/tests/test_map.cpp
        cpp/tests/test_min_max.cpp
        cpp/tests/test_name_table.cpp
        cpp/tests/test_number_list.cpp
        cpp/tests/test_print.cpp
        cpp/tests/test_search.cpp
        cpp/tests/test_sort.cpp
        cpp/tests/test_span.cpp
        cpp/tests/test_string.cpp
        cpp/tests/test_vmem.cpp
        cpp/tests/test_writer.cpp
    )

    # A build of core's memory, failure and strings configured by a header that binds memory and failure in place of
    # their defaults. It sees core's headers, the backends' included, so that the groups it leaves unbound keep theirs.
    add_library(core_configured STATIC
        src/assert.cpp
        src/memory.cpp
        src/raw_string.cpp
    )
    target_include_directories(core_configured PUBLIC $<TARGET_PROPERTY:pr_core,INTERFACE_INCLUDE_DIRECTORIES>)
    target_include_directories(core_configured PRIVATE cpp/include)
    target_compile_definitions(core_configured PUBLIC
        "PR_USER_CONFIG=\"${CMAKE_CURRENT_SOURCE_DIR}/tests/test_platform_config.h\"")
    target_link_libraries(core_configured PRIVATE pr_warnings)
    add_executable(core_config_tests tests/test_platform_config.cpp)
    target_link_libraries(core_config_tests PRIVATE core_configured test_main pr_warnings)
    # The tests' doctest header (tools/harness/test.h) prints the C++ layer's strings, which are header-only over the
    # configured core, so the layer's headers are all that this binary needs of it.
    target_include_directories(core_config_tests PRIVATE cpp/include)
    pr_add_tests(core_config_tests)

    if (PR_JS)
        pr_module_tests(core_quickjs_cpp
            quickjs_cpp/tests/test_quickjs_callback.cpp
            quickjs_cpp/tests/test_quickjs_gc.cpp
        )
    endif()
endif()
