# lib/draw's renderers beside Blend2D and CoreGraphics, on draw_features' drawings, draw_gallery's scenes and the
# captured pages. Each other engine draws through lib/draw's translator walk (pr/draw_translate.h).

# Blend2D, static, without the JIT that compiles its pipelines at run time, so that it compares with Prax's code compiled
# ahead of time like for like.
block(SCOPE_FOR VARIABLES)
    set(BLEND2D_STATIC ON)
    set(BLEND2D_NO_JIT ON)
    set(BLEND2D_NO_INSTALL ON)
    set(BLEND2D_TEST OFF)
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    pr_dependency_available(blend2d)
endblock()
compare_third_party(blend2d)

# The font bundles that the gallery's scenes and the pages set text in, which are resources of the programs that draw
# them, as Prax's build makes them.
set(COMPARE_FONT_BUNDLES ${CMAKE_CURRENT_BINARY_DIR}/font_bundle)
pr_font_bundle_fetch(${COMPARE_FONT_BUNDLES} Standard14 Complete)

# The drawings, built from Prax's sources as its examples build them, with their fonts as resources: the files of
# third_party/fonts, and the Complete bundle.
set(COMPARE_DRAWINGS ${PRAX_ROOT}/examples/draw_features)
add_library(compare_drawings STATIC
    ${COMPARE_DRAWINGS}/drawing.cpp
    ${COMPARE_DRAWINGS}/features.cpp
    ${COMPARE_DRAWINGS}/features_boxes.cpp
    ${COMPARE_DRAWINGS}/features_compose.cpp
    ${COMPARE_DRAWINGS}/features_filters.cpp
    ${COMPARE_DRAWINGS}/features_fonts.cpp
    ${COMPARE_DRAWINGS}/features_paint.cpp
    ${COMPARE_DRAWINGS}/features_shapes.cpp
    ${COMPARE_DRAWINGS}/features_text.cpp
    ${COMPARE_DRAWINGS}/limits.cpp
    ${COMPARE_DRAWINGS}/workloads.cpp
    ${PRAX_ROOT}/examples/draw_gallery/scenes.cpp
)
target_include_directories(compare_drawings PUBLIC ${PRAX_ROOT})
target_link_libraries(compare_drawings PUBLIC prax::compress_select prax::image_select prax::texture prax::app prax::file
                                              prax::draw prax::font prax::text prax::resource prax::core_cpp
                                       PRIVATE prax::color prax::image prax::path prax::svg prax::locale
                                               prax::font_select prax::compress_builtin)
pr_resources(compare_drawings ${PRAX_ROOT}/third_party/fonts@fonts)
pr_font_bundle_resources(compare_drawings FROM ${COMPARE_FONT_BUNDLES} Complete)

# What loads the captured pages of third_party/pages and lays them out, as the draw-pages benchmark loads them: the
# shell's page host, without scripts, whose captures answer in place of the network.
add_library(compare_page_host STATIC
    ${PRAX_ROOT}/tools/shell/capture_fetcher.cpp
    ${PRAX_ROOT}/tools/shell/page_host.cpp
    ${PRAX_ROOT}/tools/shell/script_engine.cpp
    ${PRAX_ROOT}/tools/shell/server_control.cpp
)
target_include_directories(compare_page_host PUBLIC ${PRAX_ROOT})
target_link_libraries(compare_page_host PUBLIC prax::compress_select prax::date_time prax::image_select prax::texture
                                               prax::app prax::audio prax::draw prax::draw_writer_select
                                               prax::layout prax::media prax::semantic compare_harness
                                        PRIVATE prax::app_select prax::html_js prax::font_bundle
                                                prax::css prax::fetch prax::fetch_select prax::font prax::html prax::tls
                                                prax::url prax::json prax::audio_memory prax::tls_select prax::net_null
                                                prax::net_select prax::http_select prax::task_select prax::http
                                                prax::storage prax::net prax::task prax::dom prax::dom_js prax::file
                                                compare_files compare_resources)
pr_font_bundle_resources(compare_page_host FROM ${COMPARE_FONT_BUNDLES} Standard14 Complete)

# The program's resources and the system's files, as the harnesses read them.
add_library(compare_resources STATIC ${PRAX_ROOT}/tools/harness/harness_resources.cpp)
target_include_directories(compare_resources PUBLIC ${PRAX_ROOT})
target_link_libraries(compare_resources PUBLIC prax::resource PRIVATE prax::resource_select)

# Speed and agreement: each drawing rendered by every engine.
compare_program(draw_compare draw_compare.cpp blend2d_engine.cpp)
target_link_libraries(draw_compare PRIVATE compare_drawings compare_page_host compare_resources compare_files compare_png
                                           blend2d::blend2d prax::css prax::html
                                           prax::draw prax::draw_cpu prax::gpu
                                           prax::gpu_memory prax::gpu_select prax::texture
                                           prax::draw_glyph_bitmap prax::draw_glyph_svg prax::path
                                           prax::text_select prax::core_cpp)
# lib/draw's GPU renderer, on the platform's device, where the installed package has it.
if (TARGET prax::draw_gpu)
    target_link_libraries(draw_compare PRIVATE prax::draw_gpu)
    target_compile_definitions(draw_compare PRIVATE COMPARE_DRAW_GPU)
endif()
if (APPLE)
    target_sources(draw_compare PRIVATE coregraphics_engine.cpp)
    target_link_libraries(draw_compare PRIVATE "-framework CoreGraphics" "-framework CoreText"
                                               "-framework CoreFoundation")
    target_compile_definitions(draw_compare PRIVATE COMPARE_DRAW_COREGRAPHICS)
endif()
