# The suites' harnesses that live with their runners, and what the suites render with.

# How a suite renders, as its harness and the viewer read it (suites/<suite>/render.txt).
add_library(suite_render STATIC suite_render.cpp)
target_include_directories(suite_render PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(suite_render PUBLIC prax::font PRIVATE prax::core_cpp prax::color prax::font_bundle pr_warnings)
target_link_libraries(suite_render PRIVATE prax::font_select)
target_link_libraries(suite_render PRIVATE prax::file harness_files harness_resources)

# The reftest harness, which the runners of every suite that compares renders drive: tools/suite/wpt/wpt.py and
# tools/suite/reftest.py.
pr_harness(reftest prax::svg reftest.cpp)
target_link_libraries(reftest PRIVATE prax::draw_glyph_bitmap prax::draw_glyph_svg)
target_compile_definitions(reftest PRIVATE PR_ROOT_DIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(reftest PRIVATE prax::compress_select prax::image_select prax::texture harness_png
                                      prax::dom draw_compare
                                      suite_render prax::image prax::compress prax::lottie
                                      prax::font prax::text prax::url prax::pdf)
target_link_libraries(reftest PRIVATE prax::font_select)
target_link_libraries(reftest PRIVATE prax::text_select)
target_link_libraries(reftest PRIVATE prax::draw prax::draw_cpu prax::gpu_memory)
target_link_libraries(reftest PRIVATE harness_files prax::file)
# The substitutes for PDF's standard 14 fonts, which the pdfium suite draws the fonts that its files do not embed in, and
# the CJK families of Noto, which it draws the CIDFonts of the CJK character collections in.
pr_font_bundle_resources(reftest Standard14 Complete)

add_subdirectory(lottie)
add_subdirectory(exr)
add_subdirectory(av1)
add_subdirectory(avif)
add_subdirectory(test262)
add_subdirectory(decode_compare)
add_subdirectory(jpeg2000)
add_subdirectory(intl)
