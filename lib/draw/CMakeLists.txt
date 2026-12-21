# Drawing: pictures recorded once and played with keyed values, one planner whose plans the CPU and GPU executors run,
# and translators that write other APIs' calls and documents (docs/draw.md).
pr_library(draw INCLUDE include
    # The vocabulary, its bounds, filters and projections, and pictures.
    src/draw.cpp
    src/draw_bounds.cpp
    src/draw_filter.cpp
    src/draw_items.cpp
    src/draw_picture.cpp
    src/draw_play.cpp
    src/draw_projection.cpp
    # Algorithms over the values: lowering, spaces and snapping, glyph placement.
    src/draw_glyph.cpp
    src/draw_border.cpp
    src/draw_lower.cpp
    src/draw_place.cpp
    src/draw_space.cpp
    src/draw_stream.cpp
    # The planner's caches: glyph and path coverage, the pictures of glyphs that paint themselves, and gradients' ramps.
    src/draw_atlas.cpp
    src/draw_color_atlas.cpp
    src/draw_glyph_cache.cpp
    src/draw_ramps.cpp
    # The planner, its plans, the streams it writes, and the renderer that runs them on an executor.
    src/draw_keyed.cpp
    src/draw_layers.cpp
    src/draw_plan.cpp
    src/draw_shadow.cpp
    src/draw_planner.cpp
    src/draw_slabs.cpp
    src/draw_streamer.cpp
    src/draw_renderer.cpp
    src/draw_renderer_backend.cpp
    src/draw_steps.cpp
    # The walk that translators share, which draws plays through another API or format.
    src/draw_translate.cpp
)
target_link_libraries(pr_draw PUBLIC prax::path prax::font prax::texture prax::geom prax::color prax::image prax::gpu
                              PRIVATE prax::core_cpp)

# Backends. The CPU backend runs plans on the CPU, on a memory device. No device's renderer is the CPU executor alone,
# so the selector does not offer it: a program that rasterizes in memory creates it with its own options.
pr_backend(draw cpu UNSELECTED INCLUDE backends/cpu/include SOURCES
    backends/cpu/src/draw_cpu.cpp
    backends/cpu/src/draw_cpu_executor.cpp
    backends/cpu/src/draw_cpu_pixels.cpp
    backends/cpu/src/draw_cpu_sample.cpp
    backends/cpu/src/draw_cpu_steps.cpp
    backends/cpu/src/draw_cpu_stream.cpp LINK prax::color prax::geom prax::image prax::path prax::simd_cpp
    prax::texture
    PUBLIC prax::gpu prax::task)

# The GPU executor runs plans on a lib/gpu device with shaders. Its shaders share their records and constants with its
# C++ (draw_records.h and draw_gpu_records.h). They compile once for devices with bindless, for the targets whose
# backends have it (Metal, Vulkan, Direct3D 12), and once for the slots alone where a device may lack bindless: WebGPU's
# and Direct3D 11's never have it, the simulator's need not, and the tests use slots alone. Metal's devices other than
# the simulator's also read their target, so a build for them alone leaves out the shaders that read a snapshot in its
# place.
pr_backend(draw gpu INCLUDE backends/gpu/include SOURCES
    backends/gpu/src/draw_gpu.cpp
    backends/gpu/src/draw_gpu_executor.cpp
    backends/gpu/src/draw_gpu_segment.cpp LINK prax::color prax::geom prax::image prax::texture
    PUBLIC prax::gpu)
if (TARGET pr_draw_gpu)
    set(reads_target PR_DRAW_GPU_READS_TARGET)
    if (PR_DEVELOP OR NOT PR_SHADER_TARGETS STREQUAL "metal" OR PR_METAL_SDK MATCHES "simulator$")
        set(reads_target "")
        target_compile_definitions(pr_draw_gpu PRIVATE PR_DRAW_GPU_HAS_SLOTS)
        pr_slang(pr_draw_gpu backends/gpu/src/draw_gpu_programs.slang VARIABLE kDrawGpuProgramSlotShaders
            INCLUDE ${PROJECT_SOURCE_DIR}/lib ${CMAKE_CURRENT_SOURCE_DIR}/include
            DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/include/pr/draw_records.h
            ${CMAKE_CURRENT_SOURCE_DIR}/backends/gpu/src/draw_gpu_records.h
            DEFINES PR_DRAW_GPU_SLOTS)
    endif()
    set(bindless_targets ${PR_SHADER_TARGETS})
    list(FILTER bindless_targets INCLUDE REGEX "^(metal|spirv|spirv_local_read|dxil)$")
    if (bindless_targets)
        target_compile_definitions(pr_draw_gpu PRIVATE PR_DRAW_GPU_HAS_BINDLESS)
        pr_slang(pr_draw_gpu backends/gpu/src/draw_gpu_programs.slang VARIABLE kDrawGpuProgramShaders
            INCLUDE ${PROJECT_SOURCE_DIR}/lib ${CMAKE_CURRENT_SOURCE_DIR}/include
            DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/include/pr/draw_records.h
            ${CMAKE_CURRENT_SOURCE_DIR}/backends/gpu/src/draw_gpu_records.h
            DEFINES ${reads_target} TARGETS ${bindless_targets})
    endif()
endif()

# The glyph decoders, which a program creates and composes into a set (pr/draw_glyph.h), so that it links the formats
# that it draws: the images of bitmap strikes, decoded by the program's image codecs, and SVG documents, which lib/svg
# draws.
pr_backend(draw glyph_bitmap UNSELECTED INCLUDE backends/glyph_bitmap/include SOURCES
    backends/glyph_bitmap/src/draw_glyph_bitmap.cpp LINK PUBLIC prax::image prax::texture)
pr_backend(draw glyph_svg UNSELECTED INCLUDE backends/glyph_svg/include SOURCES backends/glyph_svg/src/draw_glyph_svg.cpp
    LINK prax::css prax::dom prax::svg PUBLIC prax::compress prax::texture)

# The Canvas 2D executor translates plays into calls on a web page's canvases, so it builds only for the web. It
# rasterizes what the context cannot draw with a renderer that its host gives it.
pr_backend(draw canvas WHEN PR_GPU_CANVAS2D INCLUDE backends/canvas/include SOURCES
    backends/canvas/src/draw_canvas.cpp LINK prax::path PUBLIC prax::gpu)
if (TARGET pr_draw_canvas)
    pr_js_library(pr_draw_canvas backends/canvas/src/draw_canvas.js)
endif()

# The selector, which creates the renderer of a device's executor. Programs link it. The Canvas 2D executor rasterizes
# with the CPU executor, so the selector links the CPU backend where it offers the Canvas 2D executor.
pr_select(draw FIXED INCLUDE select/include SOURCES select/src/draw_select.cpp LINK prax::gpu)
if (TARGET pr_draw_canvas AND TARGET pr_draw_cpu)
    target_link_libraries(pr_draw_select PUBLIC prax::draw_cpu)
    target_compile_definitions(pr_draw_select PRIVATE PR_DRAW_HAS_CPU)
endif()

if (PR_DEVELOP)
    pr_module_tests(draw
        tests/test_draw.cpp
        tests/test_draw_atlas.cpp
        tests/test_draw_c.c
        tests/test_draw_filter.cpp
        tests/test_draw_glyph.cpp
        tests/test_draw_lower.cpp
        tests/test_draw_picture.cpp
        tests/test_draw_place.cpp
        tests/test_draw_plan.cpp
        tests/test_draw_projection.cpp
        tests/test_draw_renderer.cpp
        tests/test_draw_play.cpp
        tests/test_draw_space.cpp
    )
    target_compile_definitions(draw_tests PRIVATE PR_FONTS_DIR="${PR_TEST_FONTS_DIR}")
    target_link_libraries(draw_tests PRIVATE prax::color prax::font prax::gpu prax::gpu_memory prax::image prax::path
        prax::texture test_files)
    if (TARGET pr_draw_cpu)
        target_sources(draw_tests PRIVATE backends/cpu/tests/test_draw_cpu.cpp backends/cpu/tests/test_draw_cpu_c.c
            tests/test_draw_glyph_pictures.cpp tests/test_draw_planned.cpp tests/test_draw_translate.cpp)
        target_link_libraries(draw_tests PRIVATE prax::compress_select prax::draw_cpu prax::image_select prax::simd_cpp
            prax::task_select)
    endif()
    if (TARGET pr_draw_gpu)
        target_sources(draw_tests PRIVATE
            backends/gpu/tests/test_draw_gpu.cpp
            backends/gpu/tests/test_draw_gpu_c.c
            backends/gpu/tests/test_draw_gpu_planned.cpp
        )
        target_link_libraries(draw_tests PRIVATE prax::draw_gpu prax::gpu prax::gpu_select)
    endif()
    if (TARGET pr_draw_glyph_bitmap)
        target_sources(draw_tests PRIVATE backends/glyph_bitmap/tests/test_draw_glyph_bitmap.cpp)
        target_link_libraries(draw_tests PRIVATE prax::draw_glyph_bitmap prax::file harness_draw)
    endif()
    if (TARGET pr_draw_glyph_svg)
        target_sources(draw_tests PRIVATE backends/glyph_svg/tests/test_draw_glyph_svg.cpp
            backends/glyph_svg/tests/test_draw_glyph_svg_c.c)
        target_link_libraries(draw_tests PRIVATE prax::draw_glyph_svg harness_draw)
    endif()
    if (TARGET pr_draw_canvas)
        target_sources(draw_tests PRIVATE backends/canvas/tests/test_draw_canvas.cpp
            backends/canvas/tests/test_draw_canvas_c.c)
        target_link_libraries(draw_tests PRIVATE prax::draw_canvas prax::draw_select prax::gpu_select)
    endif()
    # On the web, the executors that draw through the page also run their tests in a page: the Canvas 2D executor's
    # against the CPU executor on the page's canvases, and the GPU executor's on the page's WebGPU.
    set(page_sources "")
    if (TARGET pr_draw_canvas)
        list(APPEND page_sources backends/canvas/tests/test_draw_canvas_page.cpp)
    endif()
    if (TARGET pr_draw_gpu)
        list(APPEND page_sources backends/gpu/tests/test_draw_gpu.cpp backends/gpu/tests/test_draw_gpu_c.c
            backends/gpu/tests/test_draw_gpu_planned.cpp)
    endif()
    if (page_sources)
        pr_page_tests(draw ${page_sources}
            PRELOAD "${PR_TEST_FONTS_DIR}/NotoSans[wdth,wght].ttf@/fonts/NotoSans[wdth,wght].ttf"
            "${PR_TEST_FONTS_DIR}/ColrTestGlyphs.ttf@/fonts/ColrTestGlyphs.ttf")
    endif()
    if (TARGET draw_page_tests)
        target_compile_definitions(draw_page_tests PRIVATE PR_FONTS_DIR="/fonts")
        target_link_libraries(draw_page_tests PRIVATE prax::draw_cpu prax::draw_select prax::font prax::gpu
            prax::gpu_memory prax::gpu_select prax::path prax::texture prax::file test_files)
        if (TARGET pr_draw_canvas)
            target_link_libraries(draw_page_tests PRIVATE prax::draw_canvas)
        endif()
        if (TARGET pr_draw_gpu)
            target_link_libraries(draw_page_tests PRIVATE prax::draw_gpu)
        endif()
    endif()
endif()
