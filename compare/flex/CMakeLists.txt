# lib/layout's flex boxes beside Yoga and Taffy, on the trees of Prax's flex benchmark (tools/bench/flex_bench), whose
# harness this builds with the other engines (flex_others.cpp).

pr_dependency_available(yoga)
file(GLOB_RECURSE COMPARE_YOGA_SOURCES CONFIGURE_DEPENDS ${yoga_SOURCE_DIR}/yoga/*.cpp)
add_library(yoga STATIC ${COMPARE_YOGA_SOURCES})
target_include_directories(yoga SYSTEM PUBLIC ${yoga_SOURCE_DIR})
compare_third_party(yoga)

# Speed: the trees laid out in each engine.
compare_program(flex_compare
    ${PRAX_ROOT}/tools/bench/flex_bench/flex_bench.cpp
    ${PRAX_ROOT}/tools/bench/flex_bench/prax_engine.cpp
    flex_others.cpp
    yoga_engine.cpp
)
target_link_libraries(flex_compare PRIVATE prax::layout yoga)

# Taffy's side is a Rust static library, which Cargo builds, optimized whatever the build type. Where Cargo is not
# installed, the comparison lays the trees out in lib/layout and Yoga only.
find_program(COMPARE_CARGO cargo)
if (COMPARE_CARGO)
    pr_dependency_available(taffy)
    set(FLEX_BENCH_TAFFY ${CMAKE_CURRENT_SOURCE_DIR}/taffy)
    set(FLEX_TAFFY_MANIFEST ${CMAKE_CURRENT_BINARY_DIR}/flex_bench_taffy)
    # Cargo names a static library as the platform does: libflex_bench_taffy.a, or flex_bench_taffy.lib with MSVC.
    set(FLEX_TAFFY_FILE ${CMAKE_STATIC_LIBRARY_PREFIX}flex_bench_taffy${CMAKE_STATIC_LIBRARY_SUFFIX})
    set(FLEX_TAFFY_LIB ${CMAKE_CURRENT_BINARY_DIR}/cargo/release/${FLEX_TAFFY_FILE})
    configure_file(${FLEX_BENCH_TAFFY}/Cargo.toml.in ${FLEX_TAFFY_MANIFEST}/Cargo.toml @ONLY)
    configure_file(${FLEX_BENCH_TAFFY}/Cargo.lock ${FLEX_TAFFY_MANIFEST}/Cargo.lock COPYONLY)
    file(GLOB_RECURSE COMPARE_TAFFY_SOURCES CONFIGURE_DEPENDS ${taffy_SOURCE_DIR}/src/*.rs)
    add_custom_command(OUTPUT ${FLEX_TAFFY_LIB}
        COMMAND ${COMPARE_CARGO} build --release --locked --quiet --manifest-path ${FLEX_TAFFY_MANIFEST}/Cargo.toml
            --target-dir ${CMAKE_CURRENT_BINARY_DIR}/cargo
        DEPENDS ${FLEX_TAFFY_MANIFEST}/Cargo.toml ${FLEX_BENCH_TAFFY}/Cargo.lock ${FLEX_BENCH_TAFFY}/src/lib.rs
            ${COMPARE_TAFFY_SOURCES}
        COMMENT "Building the flex comparison's Taffy library"
        VERBATIM)
    add_custom_target(flex_taffy_build DEPENDS ${FLEX_TAFFY_LIB})
    add_library(flex_taffy STATIC IMPORTED)
    set_target_properties(flex_taffy PROPERTIES IMPORTED_LOCATION ${FLEX_TAFFY_LIB})
    # Rust's standard library calls the system libraries that a Rust executable links on Windows.
    if (WIN32)
        set_target_properties(flex_taffy PROPERTIES INTERFACE_LINK_LIBRARIES "ws2_32;userenv;ntdll;bcrypt;synchronization")
    endif()
    add_dependencies(flex_taffy flex_taffy_build)
    target_sources(flex_compare PRIVATE taffy_engine.cpp)
    target_link_libraries(flex_compare PRIVATE flex_taffy)
endif()
target_compile_definitions(flex_compare PRIVATE FLEX_COMPARE_TAFFY=$<BOOL:${COMPARE_CARGO}>)

# Agreement: Yoga sets Prax's text. The check links lib/text and no layout, so it fails if the library comes to need
# one.
compare_program(text_yoga_check text_yoga_check.cpp)
target_link_libraries(text_yoga_check PRIVATE prax::font prax::text prax::text_select prax::core_cpp compare_files
                                              yoga)
target_compile_definitions(text_yoga_check PRIVATE PR_FONTS_DIR="${PRAX_ROOT}/third_party/fonts")
