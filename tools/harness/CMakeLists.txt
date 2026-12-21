# What the harnesses, the tools and the tests of the libraries share.

# The main() of every test binary, which installs the crash handler before doctest runs the tests, and what test.h
# declares beyond doctest. It takes core's declarations only, and the C++ layer's headers, which are header-only, so
# that each binary links the core that it tests.
add_library(test_main STATIC test_main.cpp test_main.h test.cpp test.h)
# Every test includes doctest through test.h, by its path under the root.
target_include_directories(test_main PUBLIC ${PROJECT_SOURCE_DIR}
    PRIVATE ${PROJECT_SOURCE_DIR}/lib/core/include ${PROJECT_SOURCE_DIR}/lib/core/cpp/include)
target_link_libraries(test_main PUBLIC doctest::doctest harness_clock PRIVATE pr_warnings)
# doctest's Approx takes a float as it is, without promoting it to a double, as it does with libc++ already.
target_compile_definitions(test_main PUBLIC DOCTEST_CONFIG_INCLUDE_TYPE_TRAITS)
# doctest reports a crash on an alternate signal stack, which tvOS lacks. The crash handler reports it there instead.
if (PR_TVOS)
    target_compile_definitions(test_main PUBLIC DOCTEST_CONFIG_NO_POSIX_SIGNALS)
endif()

# What the stress tests share (pr_module_stress), and the sweeps of damaged streams that the codecs' share
# (stream_damage.h).
add_library(harness_stress STATIC stress.cpp stress.h stream_damage.h)
target_include_directories(harness_stress PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(harness_stress PUBLIC prax::clock prax::core prax::core_cpp
    PRIVATE harness_clock prax::file harness_files pr_warnings)

# Reading files and framed cases, writing JSON, and the CPU's counters.
add_library(harness STATIC cpu_counters.cpp harness.cpp)
target_include_directories(harness PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(harness PUBLIC prax::core prax::core_cpp harness_clock PRIVATE pr_warnings)

# The codec sets that the tests and the tools decode with: every codec, created once.
add_library(harness_codecs STATIC harness_codecs.cpp)
target_include_directories(harness_codecs PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(harness_codecs PUBLIC prax::compress prax::image
                                     PRIVATE prax::compress_select prax::image_select pr_warnings)

# PNG files that the harnesses write.
add_library(harness_png STATIC harness_png.cpp)
target_include_directories(harness_png PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(harness_png PUBLIC prax::compress_select prax::image_select prax::core PRIVATE harness_codecs
                                         pr_warnings)

# The system's clock, for the tests and the tools.
add_library(harness_clock STATIC harness_clock.cpp)
target_include_directories(harness_clock PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(harness_clock PUBLIC prax::clock prax::core_cpp PRIVATE prax::clock_select pr_warnings)

# The system's file system, for the tests and the tools.
add_library(harness_files STATIC harness_files.cpp)
target_include_directories(harness_files PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(harness_files PUBLIC prax::file PRIVATE prax::file_select pr_warnings)

# The program's resources, for the tests and the tools.
add_library(harness_resources STATIC harness_resources.cpp)
target_include_directories(harness_resources PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(harness_resources PUBLIC prax::resource PRIVATE prax::resource_select pr_warnings)

# The files that tests read, from the system's file system.
add_library(test_files STATIC test_files.cpp)
target_include_directories(test_files PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(test_files PUBLIC harness_files test_main prax::core_cpp prax::file PRIVATE pr_warnings)

# The standard streams of a harness, and the capture of what a served run writes to them.
add_library(harness_streams STATIC harness_streams.cpp)
target_include_directories(harness_streams PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(harness_streams PUBLIC prax::core PRIVATE pr_warnings)

# The peer of the servers that tools/harness/net_peer.py runs for the tests of lib/net, lib/tls, lib/http, lib/fetch and
# lib/websocket.
add_library(net_peer STATIC net_peer.cpp)
target_include_directories(net_peer PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(net_peer PUBLIC prax::net prax::core_cpp PRIVATE prax::file harness_files pr_warnings)

# Image comparison as the SVG corpora and WPT compare, shared by the reftest harness, pr_shell, the viewer and lib/draw's
# tests. It blurs whole frames on the CPU, optimized in every build so that a Debug viewer stays interactive, except
# under MSVC, which refuses to optimize a Debug build's runtime checks.
add_library(draw_compare STATIC compare.cpp)
if (NOT (CMAKE_BUILD_TYPE STREQUAL "Debug" AND MSVC))
    target_compile_options(draw_compare PRIVATE -O2)
endif()
target_include_directories(draw_compare PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(draw_compare PUBLIC prax::core PRIVATE prax::core_cpp pr_warnings)

# The renderers of lib/draw, in the configurations that the viewer and draw_bench render with.
if (PR_TOOLS)
    add_library(draw_renderers STATIC draw_renderers.cpp)
    target_include_directories(draw_renderers PUBLIC ${PROJECT_SOURCE_DIR})
    target_link_libraries(draw_renderers PUBLIC prax::compress_select prax::image_select prax::texture
                                                prax::draw prax::gpu
                                         PRIVATE prax::draw_glyph_bitmap prax::draw_glyph_svg prax::core_cpp
                                                 pr_warnings)
    target_link_libraries(draw_renderers PRIVATE prax::draw_cpu prax::draw_gpu prax::gpu_memory prax::task_select)
endif()

# A simulated disk, a file system that loses power, damages bytes and fails operations as a test asks
# (simulated_disk.h).
add_library(simulated_disk STATIC simulated_disk.cpp)
target_include_directories(simulated_disk PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(simulated_disk PUBLIC prax::file prax::core_cpp PRIVATE pr_warnings)

# The textures that tests draw images with, and the memory device shared by tests that render in memory
# (harness_textures.h).
add_library(harness_textures INTERFACE harness_textures.h)
target_include_directories(harness_textures INTERFACE ${PROJECT_SOURCE_DIR})
target_link_libraries(harness_textures INTERFACE prax::gpu_memory prax::texture)

# lib/draw in tests (harness_draw.h): a CPU renderer on the shared memory device, and a walk of what a picture draws.
add_library(harness_draw INTERFACE harness_draw.h)
target_include_directories(harness_draw INTERFACE ${PROJECT_SOURCE_DIR})
target_link_libraries(harness_draw INTERFACE harness_textures prax::draw prax::draw_cpu)

# The fixture of the tests of Studio Kit and of the libraries over it (kit_fixture.h): a kit that sets text in font
# bundles, and the frames that drive it. Its resources, which each test that links it stages, are the bundles' files
# that the tests' fonts hold (cmake/test_data.cmake), the files that the tests set text in, so that what the tests see
# does not depend on PR_FONT_BUNDLES.
add_library(kit_fixture INTERFACE kit_fixture.h)
target_include_directories(kit_fixture INTERFACE ${PROJECT_SOURCE_DIR})
pr_font_bundle_resources(kit_fixture FROM ${PR_TEST_FONTS_DIR} Complete NotoMono NerdFontSymbols)
target_link_libraries(kit_fixture INTERFACE prax::compress_select prax::image_select prax::components_kit prax::font_bundle
                                            prax::font prax::draw prax::draw_cpu
                                            prax::layout prax::ui prax::compress prax::image
                                            prax::draw_glyph_bitmap prax::draw_glyph_svg prax::texture
                                            harness_png doctest::doctest)
target_link_libraries(kit_fixture INTERFACE prax::text_builtin)
target_link_libraries(kit_fixture INTERFACE harness_resources harness_textures prax::gpu_memory)
