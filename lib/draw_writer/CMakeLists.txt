# Plays written as documents, such as PDF and SVG. A writer draws each page through lib/draw's translator walk, and
# holds what documents need beyond drawing: codecs, a semantic tree, threads that compress.
pr_library(draw_writer INCLUDE include src/draw_writer.cpp)
target_link_libraries(pr_draw_writer PUBLIC prax::draw prax::geom prax::compress prax::semantic prax::image prax::task
                                     PRIVATE prax::core_cpp)

# Backends. The shared unit holds the text, images and gradients that formats write.
pr_backend_shared(draw_writer document SOURCES backends/shared/src/draw_writer_shared.cpp
    LINK prax::draw prax::image)
pr_backend(draw_writer pdf SHARED document INCLUDE backends/pdf/include
    SOURCES backends/pdf/src/draw_writer_pdf.cpp backends/pdf/src/draw_writer_pdf_content.cpp
            backends/pdf/src/draw_writer_pdf_output.cpp backends/pdf/src/draw_writer_pdf_structure.cpp
            backends/pdf/src/draw_writer_pdf_text.cpp
    LINK prax::color prax::draw prax::font prax::path prax::pdf prax::semantic)
pr_backend(draw_writer svg SHARED document INCLUDE backends/svg/include SOURCES backends/svg/src/draw_writer_svg.cpp
    LINK prax::draw)

# The selector for writer backends. Programs link it.
pr_select(draw_writer INCLUDE select/include SOURCES select/src/draw_writer_select.cpp)

if (PR_DEVELOP)
    pr_module_tests(draw_writer tests/test_draw_writer.cpp)
    target_compile_definitions(draw_writer_tests PRIVATE PR_FONTS_DIR="${PR_TEST_FONTS_DIR}")
    target_link_libraries(draw_writer_tests PRIVATE prax::draw prax::draw_cpu prax::font prax::path
        prax::compress_select prax::compress harness_draw test_files)
    if (TARGET pr_draw_writer_pdf)
        target_sources(draw_writer_tests PRIVATE backends/pdf/tests/test_draw_writer_pdf.cpp
                                                 backends/pdf/tests/test_draw_writer_pdf_c.c)
        target_link_libraries(draw_writer_tests PRIVATE prax::draw_writer_pdf prax::pdf prax::color prax::task_select
                                                        prax::task prax::image_select prax::image
                                                        prax::draw_glyph_bitmap prax::draw_glyph_svg)
    endif()
    if (TARGET pr_draw_writer_svg)
        target_sources(draw_writer_tests PRIVATE backends/svg/tests/test_draw_writer_svg.cpp
                                                 backends/svg/tests/test_draw_writer_svg_c.c)
        target_link_libraries(draw_writer_tests PRIVATE prax::draw_writer_svg prax::image_select prax::image)
    endif()
endif()
