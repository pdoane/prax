# Drawing: draw lists, and the backends that render them or write them as documents. Each backend is built on the
# public API of draw and path. The selector (select/) creates a renderer or a writer of a given backend.
pr_library(draw INCLUDE include
    src/draw.cpp
    src/draw_commands.cpp
    src/draw_display.cpp
    src/draw_filter.cpp
    src/draw_glyph.cpp
    src/identity.cpp
    src/draw_list.cpp
    src/draw_lower.cpp
    src/draw_projection.cpp
    src/draw_renderer.cpp
    src/draw_transform.cpp
    src/draw_writer.cpp
)
target_link_libraries(pr_draw PUBLIC prax::path prax::font prax::image prax::texture prax::geom prax::gpu prax::color
                                     prax::compress prax::semantic prax::surface prax::task
                              PRIVATE prax::core_cpp)
# The display shader, which maps a frame of lib/draw's colors to a display (pr/draw_display.h).
pr_slang(pr_draw src/draw_display.slang VARIABLE kDrawDisplayShaders)

# Code that backends share. The GPU renderers keep glyphs and paths in an atlas. The writers share a draw list walk that
# writes what the format supports, lowers some commands, and rasterizes the rest with the renderer that the caller
# provides. The CPU renderers draw into memory frames.
pr_backend_shared(draw atlas INCLUDE backends/shared/include SOURCES backends/shared/src/draw_shared_atlas.cpp
    LINK prax::font PUBLIC prax::draw prax::geom prax::path)
pr_backend_shared(draw writer SOURCES backends/shared/src/draw_shared_writer.cpp LINK prax::draw prax::path)
pr_backend_shared(draw memory SOURCES backends/shared/src/draw_shared_memory.cpp LINK prax::draw)

# Renderers.
pr_backend(draw cpu SHARED memory INCLUDE backends/cpu/include SOURCES
    backends/cpu/src/draw_cpu.cpp
    backends/cpu/src/cpu_filter.cpp
    backends/cpu/src/cpu_pixels.cpp LINK prax::color prax::path PUBLIC prax::gpu)
# The Canvas 2D renderer draws through a web page's canvases, so it builds only for the web.
pr_backend(draw canvas WHEN PR_GPU_CANVAS2D INCLUDE backends/canvas/include SOURCES backends/canvas/src/draw_canvas.cpp
    LINK prax::path prax::texture PUBLIC prax::gpu)
pr_backend(draw triangles SHARED atlas INCLUDE backends/triangles/include SOURCES
    backends/triangles/src/draw_triangles.cpp
    backends/triangles/src/draw_triangles_device.cpp LINK prax::geom prax::path prax::texture PUBLIC prax::gpu)
pr_backend(draw fragment SHARED atlas INCLUDE backends/fragment/include SOURCES
    backends/fragment/src/draw_fragment.cpp
    backends/fragment/src/draw_fragment_device.cpp
    backends/fragment/src/draw_fragment_filter.cpp
    backends/fragment/src/draw_fragment_finish.cpp
    backends/fragment/src/draw_fragment_group.cpp
    backends/fragment/src/draw_fragment_kept.cpp
    backends/fragment/src/draw_fragment_reference.cpp
    backends/fragment/src/draw_fragment_walk.cpp LINK prax::color prax::geom prax::image prax::path prax::texture
    PUBLIC prax::gpu)

# Writers. A writer rasterizes what its format cannot express with the renderer that its caller provides.
pr_backend(draw pdf SHARED writer INCLUDE backends/pdf/include SOURCES backends/pdf/src/draw_pdf.cpp LINK prax::color prax::font
    prax::pdf)
pr_backend(draw svg SHARED writer INCLUDE backends/svg/include SOURCES backends/svg/src/draw_svg.cpp)

# Build steps of backends other than compiling their sources.
if (TARGET pr_draw_canvas)
    pr_js_library(pr_draw_canvas backends/canvas/src/draw_canvas.js)
endif()
if (TARGET pr_draw_fragment)
    # The fragment renderer's shaders share the frame's constants and records with its C++ (draw_fragment_constants.h
    # and draw_fragment_records.h). They compile once for devices with bindless, and once for the slots alone.
    pr_slang(pr_draw_fragment backends/fragment/src/draw_fragment.slang VARIABLE kDrawFragmentShaders
        INCLUDE ${PROJECT_SOURCE_DIR}/lib)
    pr_slang(pr_draw_fragment backends/fragment/src/draw_fragment.slang VARIABLE kDrawFragmentSlotShaders
        INCLUDE ${PROJECT_SOURCE_DIR}/lib DEFINES PR_DRAW_FRAGMENT_SLOTS)
endif()
if (TARGET pr_draw_triangles)
    pr_slang(pr_draw_triangles backends/triangles/src/draw_triangles.slang VARIABLE kDrawTrianglesShaders)
endif()

# The selector for renderer and writer backends. Programs link it.
pr_select(draw INCLUDE select/include SOURCES select/src/draw_select.cpp LINK prax::gpu)

if (PR_DEVELOP)
    pr_module_tests(draw
        tests/test_compare.cpp
        tests/test_draw_c.c
        tests/test_draw_list.cpp
        tests/test_draw_lower.cpp
        tests/test_draw_projection.cpp
        tests/test_draw_text.cpp
        tests/test_draw_writer.cpp
    )
    pr_test_directories(draw_tests PR_FONTS_DIR=${PR_TEST_FONTS_DIR})
    target_link_libraries(draw_tests PRIVATE prax::compress_select prax::image_select prax::gpu_select prax::texture
                                             prax::draw_select draw_compare prax::path
                                             prax::color
                                             prax::image prax::compress
                                             prax::font prax::gpu prax::task prax::svg)
    target_link_libraries(draw_tests PRIVATE prax::task_select)
    target_link_libraries(draw_tests PRIVATE prax::semantic)
    target_link_libraries(draw_tests PRIVATE prax::gpu_memory)
    if (TARGET pr_draw_canvas)
        target_link_libraries(draw_tests PRIVATE prax::draw_canvas)
    endif()
    if (TARGET pr_draw_cpu)
        target_link_libraries(draw_tests PRIVATE prax::draw_cpu)
    endif()
    if (TARGET pr_draw_fragment)
        target_link_libraries(draw_tests PRIVATE prax::draw_fragment)
    endif()
    if (TARGET pr_draw_pdf)
        target_link_libraries(draw_tests PRIVATE prax::draw_pdf prax::pdf)
    endif()
    if (TARGET pr_draw_svg)
        target_link_libraries(draw_tests PRIVATE prax::draw_svg)
    endif()
    if (TARGET pr_draw_triangles)
        target_link_libraries(draw_tests PRIVATE prax::draw_triangles)
    endif()
    if (TARGET pr_draw_cpu)
        target_sources(draw_tests PRIVATE
            backends/cpu/tests/test_draw_cpu.cpp
            backends/cpu/tests/test_draw_cpu_c.c
            backends/cpu/tests/test_draw_cpu_glyph_bitmap.cpp
            backends/cpu/tests/test_draw_cpu_text.cpp
        )
    endif()
    if (TARGET pr_draw_canvas)
        target_sources(draw_tests PRIVATE backends/canvas/tests/test_draw_canvas.cpp)
        pr_page_tests(draw backends/canvas/tests/test_draw_canvas_page.cpp
            PRELOAD "${PR_TEST_FONTS_DIR}/NotoSans[wdth,wght].ttf@/fonts/NotoSans[wdth,wght].ttf"
                    "${PR_TEST_FONTS_DIR}/TwemojiSmileySbix.ttf@/fonts/TwemojiSmileySbix.ttf")
        target_link_libraries(draw_page_tests PRIVATE prax::draw_canvas prax::draw_cpu prax::font prax::path prax::gpu
                                                      prax::gpu_select)
    endif()
    if (TARGET pr_draw_pdf)
        target_sources(draw_tests PRIVATE
            backends/pdf/tests/test_draw_pdf.cpp
            backends/pdf/tests/test_draw_pdf_c.c
        )
    endif()
    if (TARGET pr_draw_svg)
        target_sources(draw_tests PRIVATE
            backends/svg/tests/test_draw_svg.cpp
            backends/svg/tests/test_draw_svg_c.c
        )
    endif()
    if (TARGET pr_draw_atlas)
        target_link_libraries(draw_tests PRIVATE prax::draw_atlas)
        target_sources(draw_tests PRIVATE
            backends/shared/tests/test_draw_shared_atlas.cpp
            backends/shared/tests/test_draw_shared_c.c
            tests/test_draw_display.cpp
        )
        if (PR_ANDROID)
            # The tests present to the windows of image readers.
            target_sources(draw_tests PRIVATE tests/test_draw_presenter_android.cpp)
            target_link_libraries(draw_tests PRIVATE mediandk)
        endif()
    endif()
    if (TARGET pr_draw_triangles)
        target_sources(draw_tests PRIVATE
            backends/triangles/tests/test_draw_triangles_c.c
            backends/triangles/tests/test_draw_triangles_device.cpp
        )
    endif()
    if (TARGET pr_draw_fragment)
        target_sources(draw_tests PRIVATE
            backends/fragment/tests/test_draw_fragment_c.c
            backends/fragment/tests/test_draw_fragment_device.cpp
        )
    endif()
    # On the web, the GPU renderers also run their tests in a page, on the page's WebGPU.
    if (TARGET draw_page_tests)
        target_link_libraries(draw_page_tests PRIVATE prax::draw_cpu)
        if (TARGET pr_draw_triangles)
            target_sources(draw_page_tests PRIVATE backends/triangles/tests/test_draw_triangles_c.c
                                                  backends/triangles/tests/test_draw_triangles_device.cpp)
            target_link_libraries(draw_page_tests PRIVATE prax::draw_triangles)
        endif()
        if (TARGET pr_draw_fragment)
            target_sources(draw_page_tests PRIVATE backends/fragment/tests/test_draw_fragment_c.c
                                                  backends/fragment/tests/test_draw_fragment_device.cpp)
            target_link_libraries(draw_page_tests PRIVATE prax::draw_fragment)
        endif()
        target_compile_definitions(draw_page_tests PRIVATE PR_FONTS_DIR="/fonts")
        target_link_libraries(draw_page_tests PRIVATE draw_compare prax::color prax::image prax::compress)
        target_link_libraries(draw_page_tests PRIVATE prax::file test_files)
    endif()
    target_link_libraries(draw_tests PRIVATE prax::file harness_files test_files)
endif()
