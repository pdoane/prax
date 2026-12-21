# The benchmarks' harnesses that live with their runner.

# What decoding each image costs with the built-in decoders, which ./dev.sh bench image-decode runs.
pr_harness(image_bench prax::image image_bench.cpp)
target_link_libraries(image_bench
    PRIVATE harness_files prax::file prax::compress_select prax::image_select prax::compress prax::image)


# What decoding AV1 still images costs in lib/av1, and AVIF files to RGB in lib/image's AVIF codec, which ./dev.sh bench
# av1 runs.
pr_harness(av1_bench prax::av1 av1_bench.cpp av1_cases.cpp)
target_link_libraries(av1_bench PRIVATE prax::heif prax::image prax::image_builtin prax::core_cpp)

# What running JavaScript costs in lib/js, which ./dev.sh bench js runs.
pr_harness(js_bench prax::js js_bench.cpp)
# What decoding, encoding and checksums cost in lib/compress's built-in codec, which ./dev.sh bench compress and
# compress-corpus run.
pr_harness(compress_bench prax::compress compress_bench.cpp)
target_link_libraries(compress_bench PRIVATE prax::compress_select)


# What an immediate-mode frame costs, declared whole and laid out and painted, which ./dev.sh bench ui runs.
pr_harness(ui_bench prax::layout ui_bench.cpp)
target_link_libraries(ui_bench PRIVATE)
target_link_libraries(ui_bench PRIVATE prax::text_builtin)
target_link_libraries(ui_bench PRIVATE prax::file harness_files)
target_compile_definitions(ui_bench PRIVATE PR_FONTS_DIR="${PROJECT_SOURCE_DIR}/third_party/fonts")

# What editing text costs at each size of document, which ./dev.sh bench text-edit runs.
pr_harness(text_edit_bench prax::text_edit text_edit_bench.cpp)
target_link_libraries(text_edit_bench PRIVATE prax::font prax::layout)
target_link_libraries(text_edit_bench PRIVATE prax::text_builtin)
target_link_libraries(text_edit_bench PRIVATE prax::file harness_files)
target_compile_definitions(text_edit_bench PRIVATE PR_FONTS_DIR="${PROJECT_SOURCE_DIR}/third_party/fonts")

# What shaping text costs with each shaper backend, which ./dev.sh bench shape runs.
pr_harness(shape_bench prax::text shape_bench.cpp)
target_link_libraries(shape_bench PRIVATE prax::text_select prax::font prax::unicode prax::file harness_files)
target_compile_definitions(shape_bench PRIVATE PR_FONTS_DIR="${PROJECT_SOURCE_DIR}/third_party/fonts")

# What a windowed view costs at each size of document, which ./dev.sh bench text-view runs.
pr_harness(text_view_bench prax::text_view text_view_bench.cpp)
target_link_libraries(text_view_bench PRIVATE prax::draw prax::draw_select prax::gpu_select
                                              prax::font prax::gpu prax::layout prax::mime prax::syntax)
target_link_libraries(text_view_bench PRIVATE prax::syntax_select)
target_link_libraries(text_view_bench PRIVATE prax::text_builtin)
target_link_libraries(text_view_bench PRIVATE prax::file harness_clock harness_files)
target_compile_definitions(text_view_bench PRIVATE PR_FONTS_DIR="${PROJECT_SOURCE_DIR}/third_party/fonts")

# The vterm benchmark (./dev.sh bench vterm), which writes program output to lib/vterm. The vterm comparison builds the
# same harness with libvterm (compare/vterm).
pr_harness(vterm_bench prax::vterm
    vterm_bench/vterm_bench.cpp
    vterm_bench/vterm_others.cpp
    vterm_bench/vterm_workloads.cpp
    vterm_bench/prax_engine.cpp
)
target_compile_definitions(vterm_bench PRIVATE
    PR_VTERM_CAPTURES_DIR="${PROJECT_SOURCE_DIR}/lib/vterm/tests/captures")

# The flex benchmark, which lays trees out in lib/layout (./dev.sh bench flex). The flex comparison builds the same
# harness with the other engines (compare/flex).
add_executable(flex_bench
    flex_bench/flex_bench.cpp
    flex_bench/flex_others.cpp
    flex_bench/prax_engine.cpp
)
target_include_directories(flex_bench PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(flex_bench PRIVATE prax::layout harness pr_warnings)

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
target_link_libraries(editor_bench PRIVATE prax::gpu_select prax::components_kit prax::icons prax::app harness
                                           harness_png prax::text
                                           prax::font_bundle
                                           prax::draw prax::gpu prax::layout prax::ui
                                           prax::ui_cpp prax::font prax::color prax::core_cpp
                                           pr_warnings)
target_link_libraries(editor_bench PRIVATE prax::text_builtin)
target_link_libraries(editor_bench PRIVATE prax::draw prax::draw_gpu)
target_link_libraries(editor_bench PRIVATE harness_files harness_resources)
pr_font_bundle_resources(editor_bench Complete)

# What a long document costs to load, scroll, hover, navigate and resize. ./dev.sh bench long-doc runs it.
add_executable(doc_bench doc_bench.cpp)
target_link_libraries(doc_bench PRIVATE prax::compress_select prax::image_select prax::gpu_select prax::html prax::app
                                        prax::gpu harness prax::font_bundle prax::font prax::css
                                        prax::layout prax::fetch prax::fetch_select prax::task pr_warnings)
target_link_libraries(doc_bench PRIVATE prax::font_select)
target_link_libraries(doc_bench PRIVATE prax::text_builtin)
target_link_libraries(doc_bench PRIVATE prax::net_null)
target_link_libraries(doc_bench PRIVATE prax::task_select prax::semantic)
target_link_libraries(doc_bench PRIVATE prax::draw prax::draw_gpu)
target_link_libraries(doc_bench PRIVATE harness_clock harness_files harness_resources)
pr_font_bundle_resources(doc_bench Complete)

# What each drawing of draw_features and draw_gallery, and each captured page, costs to record and render with each
# backend, which needs the examples' drawings. ./dev.sh bench draw and draw-pages run it.
if ((APPLE OR WIN32) AND PR_EXAMPLES)
    add_executable(draw_bench draw_bench.cpp)
    target_link_libraries(draw_bench PRIVATE prax::compress_select prax::image_select prax::gpu_select
                                             draw_features_drawings draw_gallery_scenes draw_renderers harness
                                             page_host prax::app prax::css prax::html prax::layout
                                             prax::gpu pr_warnings)
    target_link_libraries(draw_bench PRIVATE prax::draw prax::text_select prax::draw_writer_pdf prax::draw_writer_svg)
    target_link_libraries(draw_bench PRIVATE harness_files harness_resources)
target_link_libraries(draw_bench PRIVATE prax::task_select)

    # What lib/draw's planner costs to plan draw_features' drawings. ./dev.sh bench draw-plan runs it.
    add_executable(draw_plan_bench draw_plan_bench.cpp)
    target_link_libraries(draw_plan_bench PRIVATE draw_features_drawings harness harness_files harness_resources
                                                  harness_png prax::app prax::draw
                                                  prax::draw_cpu prax::gpu prax::gpu_memory
                                                  prax::text_select pr_warnings)
    # Its gpu frames rows render with lib/draw's GPU executor, on the platform's device.
    if (TARGET pr_draw_gpu)
        target_link_libraries(draw_plan_bench PRIVATE prax::draw_gpu prax::gpu_select)
        target_compile_definitions(draw_plan_bench PRIVATE PR_DRAW_PLAN_BENCH_GPU)
    endif()
endif()

# The minimal draw clients whose linked sizes ./dev.sh size draw reports.
add_subdirectory(draw_size)

# The documents whose content multiplies or runs long (tools/bench/gen_limits.py), drawn and printed, which ./dev.sh
# bench limits runs.
pr_harness(limits_bench prax::html limits_bench.cpp)
target_link_libraries(limits_bench PRIVATE prax::dom prax::draw prax::font prax::layout prax::lottie prax::svg
                                           prax::text)
target_link_libraries(limits_bench PRIVATE prax::text_builtin)
target_link_libraries(limits_bench PRIVATE prax::file harness_clock harness_files)
target_compile_definitions(limits_bench PRIVATE PR_FONTS_DIR="${PROJECT_SOURCE_DIR}/third_party/fonts")

# What a long PDF costs to open, show, jump through, search and read through lib/pdf, which ./dev.sh bench pdf-doc runs.
pr_harness(pdf_bench prax::pdf pdf_bench.cpp)
target_link_libraries(pdf_bench PRIVATE harness_files prax::file prax::compress_select prax::image_select prax::font
                                        prax::font_select prax::draw prax::semantic)
