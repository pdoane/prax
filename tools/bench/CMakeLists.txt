# The benchmarks' harnesses that live with their runner.

# What decoding each image costs with the built-in decoders, which ./dev.sh bench image-decode runs.
pr_harness(image_bench prax::image image_bench.cpp)
target_link_libraries(image_bench PRIVATE prax::compress_select prax::image_select prax::compress prax::image)

# What converting numbers to text and back costs in lib/core and in the standard library's <charconv>, which
# ./dev.sh bench numbers runs.
pr_harness(number_bench prax::core_cpp number_bench.cpp)

# What running JavaScript costs in lib/js, beside QuickJS on the same scripts, which ./dev.sh bench js runs.
pr_harness(js_bench prax::js js_bench.cpp)
target_link_libraries(js_bench PRIVATE prax::quickjs)

# The reference libraries of Deflate and Brotli, which compress_bench compares lib/compress with, built from their
# sources for the development build alone: zlib without its gzip file functions, and Brotli's decoder and encoder.
# Zstandard's is tools/suite/zstd's.
pr_dependency_available(zlib brotli)
add_library(zlib_reference STATIC
    ${zlib_SOURCE_DIR}/adler32.c ${zlib_SOURCE_DIR}/compress.c ${zlib_SOURCE_DIR}/crc32.c ${zlib_SOURCE_DIR}/deflate.c
    ${zlib_SOURCE_DIR}/infback.c ${zlib_SOURCE_DIR}/inffast.c ${zlib_SOURCE_DIR}/inflate.c
    ${zlib_SOURCE_DIR}/inftrees.c ${zlib_SOURCE_DIR}/trees.c ${zlib_SOURCE_DIR}/uncompr.c ${zlib_SOURCE_DIR}/zutil.c)
target_include_directories(zlib_reference SYSTEM PUBLIC ${zlib_SOURCE_DIR})
file(GLOB brotli_sources ${brotli_SOURCE_DIR}/c/common/*.c ${brotli_SOURCE_DIR}/c/dec/*.c ${brotli_SOURCE_DIR}/c/enc/*.c)
add_library(brotli_reference STATIC ${brotli_sources})
target_include_directories(brotli_reference SYSTEM PUBLIC ${brotli_SOURCE_DIR}/c/include)
pr_third_party(zlib_reference brotli_reference)

# What decoding and encoding cost in lib/compress's built-in codec, beside the reference libraries and, on Apple's
# platforms, libcompression, which ./dev.sh bench compress and compress-corpus run.
pr_harness(compress_bench prax::compress compress_bench.cpp)
target_link_libraries(compress_bench PRIVATE prax::compress_select zlib_reference brotli_reference zstd_reference)
# zlib's input is const, as its streams only read it.
target_compile_definitions(compress_bench PRIVATE ZLIB_CONST)
if (APPLE)
    target_link_libraries(compress_bench PRIVATE compression)
endif()

# What formatting costs with pr/format.h's format strings and with the standard library's <format>, which ./dev.sh
# bench format runs.
pr_harness(format_bench prax::core_cpp format_bench.cpp)

# What an immediate-mode frame costs, declared whole and laid out and painted, which ./dev.sh bench ui runs.
pr_harness(ui_bench prax::layout ui_bench.cpp)
target_link_libraries(ui_bench PRIVATE)
target_link_libraries(ui_bench PRIVATE prax::text_harfbuzz)
target_compile_definitions(ui_bench PRIVATE PR_FONTS_DIR="${PROJECT_SOURCE_DIR}/third_party/fonts")

# What editing text costs at each size of document, which ./dev.sh bench text-edit runs.
pr_harness(text_edit_bench prax::text_edit text_edit_bench.cpp)
target_link_libraries(text_edit_bench PRIVATE prax::font prax::layout)
target_link_libraries(text_edit_bench PRIVATE prax::text_harfbuzz)
target_compile_definitions(text_edit_bench PRIVATE PR_FONTS_DIR="${PROJECT_SOURCE_DIR}/third_party/fonts")

# What a windowed view costs at each size of document, which ./dev.sh bench text-view runs.
pr_harness(text_view_bench prax::text_view text_view_bench.cpp)
target_link_libraries(text_view_bench PRIVATE prax::draw_select prax::gpu_select prax::draw prax::font prax::gpu
                                              prax::layout prax::mime prax::syntax)
target_link_libraries(text_view_bench PRIVATE prax::syntax_select)
target_link_libraries(text_view_bench PRIVATE prax::text_harfbuzz)
target_compile_definitions(text_view_bench PRIVATE PR_FONTS_DIR="${PROJECT_SOURCE_DIR}/third_party/fonts")

# The wasm-engines benchmark (./dev.sh bench wasm-engines), which runs the same modules in lib/wasm's interpreter and in
# wasm3's, built from its core sources without its WASI and libc bindings.
pr_dependency_available(wasm3)
add_library(wasm3 STATIC
    ${wasm3_SOURCE_DIR}/source/m3_bind.c ${wasm3_SOURCE_DIR}/source/m3_code.c ${wasm3_SOURCE_DIR}/source/m3_compile.c
    ${wasm3_SOURCE_DIR}/source/m3_core.c ${wasm3_SOURCE_DIR}/source/m3_emit.c ${wasm3_SOURCE_DIR}/source/m3_env.c
    ${wasm3_SOURCE_DIR}/source/m3_exec.c ${wasm3_SOURCE_DIR}/source/m3_function.c ${wasm3_SOURCE_DIR}/source/m3_info.c
    ${wasm3_SOURCE_DIR}/source/m3_module.c ${wasm3_SOURCE_DIR}/source/m3_optimize.c
    ${wasm3_SOURCE_DIR}/source/m3_parse.c)
target_include_directories(wasm3 SYSTEM PUBLIC ${wasm3_SOURCE_DIR}/source)
pr_third_party(wasm3)

pr_harness(wasm_bench prax::wasm wasm_bench.cpp)
target_link_libraries(wasm_bench PRIVATE wasm3)

# The vterm benchmark (./dev.sh bench vterm), which writes the same program output to lib/vterm and to libvterm.
# libvterm is built from its sources, as its Makefile builds them.
pr_dependency_available(libvterm)
file(GLOB PR_LIBVTERM_SOURCES CONFIGURE_DEPENDS ${libvterm_SOURCE_DIR}/src/*.c)
add_library(libvterm STATIC ${PR_LIBVTERM_SOURCES})
target_include_directories(libvterm SYSTEM PUBLIC ${libvterm_SOURCE_DIR}/include)
target_include_directories(libvterm PRIVATE ${libvterm_SOURCE_DIR}/src)
set_target_properties(libvterm PROPERTIES C_STANDARD 99)
pr_third_party(libvterm)

pr_harness(vterm_bench prax::vterm
    vterm_bench/vterm_bench.cpp
    vterm_bench/vterm_workloads.cpp
    vterm_bench/prax_engine.cpp
    vterm_bench/libvterm_engine.cpp
)
target_link_libraries(vterm_bench PRIVATE libvterm)
target_compile_definitions(vterm_bench PRIVATE
    PR_VTERM_CAPTURES_DIR="${PROJECT_SOURCE_DIR}/lib/vterm/tests/captures")

# The program that the terminals benchmark (./dev.sh bench terminals, macOS only) runs in each terminal application.
# It writes the vterm benchmark's workloads to its tty.
if (APPLE)
    add_executable(terminal_feed terminal_feed.cpp vterm_bench/vterm_workloads.cpp)
    target_include_directories(terminal_feed PRIVATE ${PROJECT_SOURCE_DIR})
    target_link_libraries(terminal_feed PRIVATE harness pr_warnings)
    target_compile_definitions(terminal_feed PRIVATE
        PR_VTERM_CAPTURES_DIR="${PROJECT_SOURCE_DIR}/lib/vterm/tests/captures")
endif()

# Checks that the benchmark's adapters for lib/vterm and libvterm hold the same text after the same input.
add_executable(vterm_libvterm_check
    vterm_bench/vterm_libvterm_check.cpp
    vterm_bench/prax_engine.cpp
    vterm_bench/libvterm_engine.cpp
)
target_include_directories(vterm_libvterm_check PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(vterm_libvterm_check PRIVATE prax::vterm prax::core_cpp libvterm pr_warnings)
pr_add_test(vterm_libvterm_check COMMAND vterm_libvterm_check)

# The flex benchmark, which lays the same trees out in lib/layout, Yoga and Taffy (./dev.sh bench flex). Taffy's side
# is a Rust static library, which Cargo builds, optimized whatever the build type. Where Cargo is not installed, the
# harness lays the trees out in lib/layout and Yoga only, with no reference to check their boxes against.
pr_dependency_available(yoga)
file(GLOB_RECURSE PR_YOGA_SOURCES CONFIGURE_DEPENDS ${yoga_SOURCE_DIR}/yoga/*.cpp)
add_library(yoga STATIC ${PR_YOGA_SOURCES})
target_include_directories(yoga SYSTEM PUBLIC ${yoga_SOURCE_DIR})
pr_third_party(yoga)

add_executable(flex_bench
    flex_bench/flex_bench.cpp
    flex_bench/prax_engine.cpp
    flex_bench/yoga_engine.cpp
)
target_include_directories(flex_bench PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(flex_bench PRIVATE prax::layout harness yoga pr_warnings)

find_program(PR_CARGO cargo)
if (PR_CARGO)
    pr_dependency_available(taffy)
    set(FLEX_BENCH_TAFFY ${CMAKE_CURRENT_SOURCE_DIR}/flex_bench/taffy)
    set(FLEX_BENCH_TAFFY_MANIFEST ${CMAKE_CURRENT_BINARY_DIR}/flex_bench_taffy)
    # Cargo names a static library as the platform does: libflex_bench_taffy.a, or flex_bench_taffy.lib with MSVC.
    set(FLEX_BENCH_TAFFY_FILE ${CMAKE_STATIC_LIBRARY_PREFIX}flex_bench_taffy${CMAKE_STATIC_LIBRARY_SUFFIX})
    set(FLEX_BENCH_TAFFY_LIB ${CMAKE_CURRENT_BINARY_DIR}/cargo/release/${FLEX_BENCH_TAFFY_FILE})
    configure_file(${FLEX_BENCH_TAFFY}/Cargo.toml.in ${FLEX_BENCH_TAFFY_MANIFEST}/Cargo.toml @ONLY)
    configure_file(${FLEX_BENCH_TAFFY}/Cargo.lock ${FLEX_BENCH_TAFFY_MANIFEST}/Cargo.lock COPYONLY)
    file(GLOB_RECURSE PR_TAFFY_SOURCES CONFIGURE_DEPENDS ${taffy_SOURCE_DIR}/src/*.rs)
    add_custom_command(OUTPUT ${FLEX_BENCH_TAFFY_LIB}
        COMMAND ${PR_CARGO} build --release --locked --quiet --manifest-path ${FLEX_BENCH_TAFFY_MANIFEST}/Cargo.toml
            --target-dir ${CMAKE_CURRENT_BINARY_DIR}/cargo
        DEPENDS ${FLEX_BENCH_TAFFY_MANIFEST}/Cargo.toml ${FLEX_BENCH_TAFFY}/Cargo.lock ${FLEX_BENCH_TAFFY}/src/lib.rs
            ${PR_TAFFY_SOURCES}
        COMMENT "Building the flex benchmark's Taffy library"
        VERBATIM)
    add_custom_target(flex_bench_taffy_build DEPENDS ${FLEX_BENCH_TAFFY_LIB})
    add_library(flex_bench_taffy STATIC IMPORTED)
    set_target_properties(flex_bench_taffy PROPERTIES IMPORTED_LOCATION ${FLEX_BENCH_TAFFY_LIB})
    # Rust's standard library calls the system libraries that a Rust executable links on Windows.
    if (WIN32)
        set_target_properties(flex_bench_taffy PROPERTIES INTERFACE_LINK_LIBRARIES "ws2_32;userenv;ntdll;bcrypt")
    endif()
    add_dependencies(flex_bench_taffy flex_bench_taffy_build)
    target_sources(flex_bench PRIVATE flex_bench/taffy_engine.cpp)
    target_link_libraries(flex_bench PRIVATE flex_bench_taffy)
endif()
target_compile_definitions(flex_bench PRIVATE PR_FLEX_BENCH_TAFFY=$<BOOL:${PR_CARGO}>)

# A check that Yoga can set Prax text. It links lib/text and no layout, so it fails if the library comes to need one.
add_executable(text_yoga_check flex_bench/text_yoga_check.cpp)
target_link_libraries(text_yoga_check PRIVATE prax::font prax::text prax::core_cpp yoga pr_warnings)
target_link_libraries(text_yoga_check PRIVATE prax::text_harfbuzz)
target_compile_definitions(text_yoga_check PRIVATE PR_FONTS_DIR="${PR_TEST_FONTS_DIR}")
pr_add_test(text_yoga_check COMMAND text_yoga_check)

# What the editor's frames cost, by stage, on the platform's device, over fixtures of the benchmark's own: the
# editor in Studio Kit's widgets, and in lib/ui's elements and components. ./dev.sh bench ui runs it.
add_executable(editor_bench
    editor_bench/main.cpp
    editor_bench/host.cpp
    editor_bench/editor_state.cpp
    editor_bench/editor_view.cpp
    editor_bench/element_view.cpp
    editor_bench/element_widgets.cpp
    editor_bench/hud.cpp
)
target_include_directories(editor_bench PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(editor_bench PRIVATE prax::gpu_select prax::studio_kit prax::studio_icons prax::app harness
                                           harness_png prax::text
                                           prax::font_bundle
                                           prax::draw prax::gpu prax::layout prax::ui
                                           prax::ui_cpp prax::font prax::color prax::core_cpp
                                           pr_warnings)
target_link_libraries(editor_bench PRIVATE prax::text_harfbuzz)
target_link_libraries(editor_bench PRIVATE prax::draw_fragment)
pr_font_bundle_resources(editor_bench Complete)

# What a long document costs to load, scroll, hover, navigate and resize. ./dev.sh bench long-doc runs it.
add_executable(doc_bench doc_bench.cpp)
target_link_libraries(doc_bench PRIVATE prax::compress_select prax::image_select prax::gpu_select prax::html
                                        prax::draw prax::gpu harness prax::font_bundle prax::font prax::css
                                        prax::layout prax::fetch prax::fetch_select prax::task pr_warnings)
target_link_libraries(doc_bench PRIVATE prax::font_select)
target_link_libraries(doc_bench PRIVATE prax::text_harfbuzz)
target_link_libraries(doc_bench PRIVATE prax::net_null)
target_link_libraries(doc_bench PRIVATE prax::task_select)
target_link_libraries(doc_bench PRIVATE prax::draw_fragment)
pr_font_bundle_resources(doc_bench Complete)

# What each drawing of draw_features costs to record and render with each backend, which needs the examples' drawings.
# ./dev.sh bench draw runs it.
if ((APPLE OR WIN32) AND PR_EXAMPLES)
    add_executable(draw_bench draw_bench.cpp)
    target_link_libraries(draw_bench PRIVATE prax::compress_select prax::image_select prax::gpu_select
                                             draw_features_drawings draw_gallery_scenes draw_renderers harness
                                             prax::app

                                             prax::draw prax::gpu pr_warnings)
    target_link_libraries(draw_bench PRIVATE prax::text_select)
endif()

# The documents of suites/prax-limits, whose content multiplies or runs long, drawn and printed, which ./dev.sh bench
# limits runs.
pr_harness(limits_bench prax::html limits_bench.cpp)
target_link_libraries(limits_bench PRIVATE prax::dom prax::draw prax::font prax::layout prax::lottie prax::svg prax::text)
target_link_libraries(limits_bench PRIVATE prax::text_harfbuzz)
target_compile_definitions(limits_bench PRIVATE PR_FONTS_DIR="${PROJECT_SOURCE_DIR}/third_party/fonts")
