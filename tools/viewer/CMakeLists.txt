if (APPLE OR WIN32)
    # The documents that the viewer shows: the corpora's documents, the pipelines that show them, and conversions.
    add_library(viewer_documents STATIC
        conversions.cpp
        document_tree.cpp
        documents.cpp
        source_lottie.cpp
        suite_lottie.cpp
        suite_markdown.cpp
        suite_mathml.cpp
        suite_pdfium.cpp
        suite_pdfjs.cpp
        suite_prax.cpp
        suite_prince.cpp
        suite_svg.cpp
        suite_wpt.cpp
        panes.cpp
        pipeline.cpp
        semantics.cpp
        source_html.cpp
        source_pdf.cpp
    )
    target_include_directories(viewer_documents PUBLIC ${PROJECT_SOURCE_DIR})
    target_compile_definitions(viewer_documents PRIVATE
        PR_SUITES_DIR="${PROJECT_SOURCE_DIR}/suites"
        PR_SUITES_BUILD_DIR="${PROJECT_BINARY_DIR}/suites"
        PR_TEX_TESTS_DIR="${PROJECT_SOURCE_DIR}/lib/tex/tests"
        PR_THIRD_PARTY_DIR="${PROJECT_SOURCE_DIR}/third_party"
        PR_VIEWER_CACHE_DIR="${PROJECT_BINARY_DIR}/viewer-cache")
    target_link_libraries(viewer_documents PUBLIC prax::compress_select prax::image_select prax::texture
                                                  prax::draw prax::draw_writer prax::draw_writer_select draw_compare
                                                  draw_renderers
                                                  suite_render prax::text
                                                  prax::app prax::clock prax::lottie prax::pdf prax::font prax::semantic
                                           PRIVATE capture_fetcher prax::core_cpp
                                                   prax::gpu prax::json prax::html
                                                   prax::css
                                                   prax::dom prax::layout prax::html_js
                                                   prax::fetch prax::fetch_select prax::net prax::http prax::tls
                                                   prax::storage prax::font_bundle prax::compress prax::image
                                                   pr_warnings)
    target_link_libraries(viewer_documents PRIVATE prax::font_select)
    target_link_libraries(viewer_documents PUBLIC prax::text_select PRIVATE prax::date_time)
    target_link_libraries(viewer_documents PRIVATE prax::tls_select)
    target_link_libraries(viewer_documents PRIVATE prax::net_select)
    target_link_libraries(viewer_documents PRIVATE prax::http_select)
    if (APPLE)
        target_link_libraries(viewer_documents PRIVATE "-framework CoreGraphics")
    endif()
    target_link_libraries(viewer_documents PRIVATE prax::file harness_clock harness_files harness_resources)
    # The substitutes for PDF's standard 14 fonts, and the Complete bundle for what they lack (installViewerFonts), which
    # every program of the documents carries.
    pr_font_bundle_resources(viewer_documents Standard14 Complete)

    # The viewer: the documents, rendered by each renderer, beside its controls in Studio Kit.
    add_executable(viewer viewer.cpp ui.cpp)
    target_link_libraries(viewer PRIVATE prax::compress_select prax::image_select prax::gpu_select viewer_documents
                                         prax::app prax::webview
                                         prax::draw prax::draw_display prax::draw_select
                                         prax::app_select
                                         prax::font
                                         prax::font_bundle prax::geom prax::gpu prax::layout
                                         prax::components_kit prax::text prax::ui prax::core_cpp pr_warnings)
    target_link_libraries(viewer PRIVATE prax::text_select)
    target_link_libraries(viewer PRIVATE prax::webview_select)
    target_link_libraries(viewer PRIVATE prax::app_host prax::command prax::net_select)
    target_link_libraries(viewer PRIVATE harness_clock harness_files harness_resources)

    # The tests of the viewer's own logic.
    add_executable(viewer_tests tests/test_panes.cpp tests/test_pipeline.cpp tests/test_semantics.cpp
                                tests/test_source_html.cpp tests/test_source_pdf.cpp tests/test_zoom.cpp)
    target_link_libraries(viewer_tests PRIVATE test_main viewer_documents prax::draw prax::core prax::core_cpp
                                               harness_clock harness_draw harness_textures pr_warnings)
    pr_add_tests(viewer_tests)
endif()
