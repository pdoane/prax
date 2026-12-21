# PDF: the file layer, which reads a file's objects, cross-reference data and streams, recovers a damaged file, decrypts
# an encrypted one, decodes the standard filters, and writes a file and the operations of its content streams through a
# serializer of the same values; and the document layer, the catalog, the page tree and resources, the interpreter that
# records a page's content as a picture, and the text that the pages show, in reading order, with the geometry of
# lib/text that selects it. Its Flate streams go through a set of compression codecs, its encryption through lib/digest's
# hashes and lib/cipher's ciphers, its text strings decode through lib/charset, its metadata parses through lib/xml, its
# colors convert through lib/color, and its images decode through lib/image and the texture cache.
pr_library(pdf INCLUDE include
    src/pdf.cpp
    src/pdf_annotation.cpp
    src/pdf_appearance.cpp
    src/pdf_cmap.cpp
    src/pdf_color.cpp
    src/pdf_content.cpp
    src/pdf_decode.cpp
    src/pdf_document.cpp
    src/pdf_draw.cpp
    src/pdf_encoding.cpp
    src/pdf_file.cpp
    src/pdf_filter.cpp
    src/pdf_font.cpp
    src/pdf_font_substitute.cpp
    src/pdf_function.cpp
    src/pdf_image.cpp
    src/pdf_model.cpp
    src/pdf_optional.cpp
    src/pdf_outline.cpp
    src/pdf_security.cpp
    src/pdf_semantics.cpp
    src/pdf_shading.cpp
    src/pdf_structure.cpp
    src/pdf_syntax.cpp
    src/pdf_text.cpp
    src/pdf_validate.cpp
    src/pdf_writer.cpp
)
pr_generated(pr_pdf pdf src/pdf_model_data.cpp)
pr_generated(pr_pdf pdf_cmaps src/pdf_cmap_data.cpp)
pr_generated(pr_pdf pdf_fonts src/pdf_standard_fonts.cpp)
target_link_libraries(pr_pdf PUBLIC prax::core prax::compress prax::task prax::draw prax::font prax::image prax::texture
                                    prax::geom prax::semantic prax::text
                             PRIVATE prax::core_cpp prax::ccitt prax::charset prax::cipher prax::digest prax::jbig2
                                     prax::jpeg2000 prax::png prax::color prax::path prax::unicode prax::xml)

if (PR_DEVELOP)
    pr_module_tests(pdf
        tests/test_pdf.cpp
        tests/test_pdf_color.cpp
        tests/test_pdf_content.cpp
        tests/test_pdf_document.cpp
        tests/test_pdf_draw.cpp
        tests/test_pdf_file.cpp
        tests/test_pdf_filter.cpp
        tests/test_pdf_font.cpp
        tests/test_pdf_function.cpp
        tests/test_pdf_security.cpp
        tests/test_pdf_semantics.cpp
        tests/test_pdf_text.cpp
        tests/test_pdf_image.cpp
        tests/test_pdf_validate.cpp
        tests/test_pdf_writer.cpp
        tests/test_pdf_c.c
    )
    target_link_libraries(pdf_tests PRIVATE prax::cipher prax::compress prax::compress_builtin prax::digest
                                            prax::task_builtin prax::draw prax::image prax::color prax::font
                                            prax::font_bundle prax::semantic prax::text prax::texture
                                            harness_codecs harness_draw harness_files harness_resources
                                            harness_textures test_files)
    # The substitutes for the standard 14 fonts, whose widths the tests compare with the fonts' own.
    pr_font_bundle_resources(pdf_tests Standard14)
    target_compile_definitions(pdf_tests PRIVATE PR_FONTS_DIR="${PR_TEST_FONTS_DIR}" PR_PDFS_DIR="${PR_TEST_PDFS_DIR}")

    # The pdf-objects harness, which tools/suite/pdf_objects.py drives.
    pr_harness(pdf_objects prax::pdf tests/pdf_objects.cpp)
    target_link_libraries(pdf_objects PRIVATE prax::compress_select prax::digest)
endif()
