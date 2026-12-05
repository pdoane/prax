# HTML: its elements, parsing, and the Window, which runs documents' scripts in the QuickJS layer.
pr_library(html INCLUDE include
    src/html_page.cpp
    src/html_browsing_context.cpp
    src/html_pointer.cpp
    src/html.cpp
    src/html_boxes.cpp
    src/html_canvas.cpp
    src/html_adjust.cpp
    src/html_charset.cpp
    src/html_custom_elements.cpp
    src/html_document.cpp
    src/html_error.cpp
    src/html_focus.cpp
    src/html_forms.cpp
    src/html_message.cpp
    src/html_performance.cpp
    src/html_history.cpp
    src/html_hints.cpp
    src/html_image.cpp
    src/html_image_source.cpp
    src/html_link.cpp
    src/html_markdown.cpp
    src/html_parser.cpp
    src/html_render_blocking.cpp
    src/html_serialize.cpp
    src/html_storage.cpp
    src/html_structure.cpp
    src/html_svg_image.cpp
    src/html_table.cpp
    src/html_tokenizer.cpp
    src/html_media.cpp
    src/html_media_source.cpp
    src/html_view.cpp
    src/html_window.cpp
    src/html_xml.cpp
)
target_link_libraries(pr_html PUBLIC prax::texture prax::text_edit prax::unicode prax::audio
                                      prax::app prax::color prax::canvas prax::gpu prax::charset prax::css prax::dom
                                      prax::fetch prax::svg prax::url prax::image prax::media prax::draw prax::layout
                                     prax::markdown prax::storage prax::task
                              PRIVATE prax::core_cpp prax::mathml prax::net prax::html_entity prax::text prax::locale prax::mime
                                      prax::structured_field)

# The scripts of HTML documents, run by lib/js.
pr_library(html_js INCLUDE js/include
    js/src/html_console_js.cpp
    js/src/html_cross_origin_js.cpp
    js/src/html_custom_elements_js.cpp
    js/src/html_document_js.cpp
    js/src/html_elements_js.cpp
    js/src/html_forms_js.cpp
    js/src/html_media_js.cpp
    js/src/html_modules_js.cpp
    js/src/html_message_js.cpp
    js/src/html_performance_js.cpp
    js/src/html_window_js.cpp
    js/src/html_js.cpp
)
target_link_libraries(pr_html_js PUBLIC prax::html prax::js
                                 PRIVATE prax::canvas_js prax::charset_js prax::css_js prax::dom_js prax::fetch_js
                                         prax::mathml_js prax::svg_js prax::url_js prax::wasm_js prax::xhr_js
                                         prax::webidl_js prax::webidl_js_cpp
                                         prax::dom prax::url prax::core_cpp)
pr_module_tests(html_js
    js/tests/test_html_js.cpp
    js/tests/test_windows_js.cpp
)
target_link_libraries(html_js_tests PRIVATE prax::dom prax::font prax::html prax::js prax::text)
target_link_libraries(html_js_tests PRIVATE prax::text_harfbuzz)
target_compile_definitions(html_js_tests PRIVATE PR_FONTS_DIR="${PR_TEST_FONTS_DIR}")

pr_library(html_quickjs INCLUDE quickjs/include
    quickjs/src/custom_elements_quickjs.cpp
    quickjs/src/html_bindings_quickjs.cpp
    quickjs/src/html_clone_quickjs.cpp
    quickjs/src/html_elements_quickjs.cpp
    quickjs/src/html_forms_quickjs.cpp
    quickjs/src/html_media_source_quickjs.cpp
    quickjs/src/html_message_quickjs.cpp
    quickjs/src/html_performance_quickjs.cpp
    quickjs/src/html_console_quickjs.cpp
    quickjs/src/html_quickjs.cpp
)
target_link_libraries(pr_html_quickjs PUBLIC prax::html prax::quickjs prax::css_quickjs
                                             prax::dom_quickjs PRIVATE
                                      prax::canvas_quickjs prax::core_quickjs_cpp prax::dom prax::fetch_quickjs
                                      prax::webidl_quickjs_cpp prax::url)

if (PR_DEVELOP)
    # What the tests of lib/html host without a script engine: a fetcher that they answer, and modules that they parse.
    add_library(html_test_fetch STATIC tests/support/html_test_fetch.cpp)
    target_link_libraries(html_test_fetch PUBLIC prax::dom prax::html
                                          PRIVATE prax::core_cpp pr_warnings prax::url)
    target_link_libraries(html_test_fetch PUBLIC prax::net_null)
    target_link_libraries(html_test_fetch PUBLIC prax::fetch)
    pr_module_tests(html
        tests/test_html_page.cpp
        tests/test_html_browsing_context.cpp
        tests/test_html_c.c
        tests/test_html_charset.cpp
        tests/test_html_forms.cpp
        tests/test_html_hit.cpp
        tests/test_html_markdown.cpp
        tests/test_fonts.cpp
        tests/test_parser.cpp
        tests/test_html_render.cpp
        tests/test_html_storage.cpp
        tests/test_html_structure.cpp
        tests/test_html_style.cpp
        tests/test_html_view.cpp
        tests/test_timer.cpp
        tests/test_tokenizer.cpp
    )
    # A browsing context's fetches on a network whose loop is a thread of its own, over the platform's sockets.
    if (PR_NET_SOCKETS AND PR_PLATFORM_THREADS)
        target_sources(html_tests PRIVATE tests/test_html_fetch_thread.cpp)
        target_link_libraries(html_tests PRIVATE prax::net_sockets)
    endif()
    # Rendering shapes text with HarfBuzz, using the fonts in the checkout.
    target_link_libraries(html_tests PRIVATE prax::texture prax::compress_select prax::image_select prax::app
                                     prax::css prax::image prax::compress prax::draw prax::dom prax::font
                                     prax::layout prax::markdown html_test_fetch prax::task prax::locale prax::fetch
                                     prax::svg prax::url)
    target_link_libraries(html_tests PRIVATE prax::text_harfbuzz)
    target_link_libraries(html_tests PRIVATE prax::task_builtin prax::task_select)
    target_link_libraries(html_tests PRIVATE harness_textures)
    target_link_libraries(html_tests PRIVATE prax::draw_cpu prax::fetch)
    target_compile_definitions(html_tests PRIVATE
        PR_FONTS_DIR="${PR_TEST_FONTS_DIR}"
        PR_HTML5LIB_DIR="${PR_TEST_HTML5LIB_DIR}"
        PR_HTML_TEST_DIR="${CMAKE_CURRENT_BINARY_DIR}/html_tests_files")

    # The Markdown DOM harness, which tools/suite/markdown/markdown_dom.py drives.
    pr_harness(markdown_dom prax::html tests/markdown_dom.cpp)
    target_link_libraries(markdown_dom PRIVATE prax::markdown prax::dom)

    # The html5lib tokenizer harness, which tools/suite/html_tokens.py drives.
    pr_harness(html_tokens prax::html tests/html_tokens.cpp)

    # The tree construction harness, which tools/suite/html_tree.py drives.
    pr_harness(html_tree prax::html tests/html_tree.cpp)

    # The engine's own HTML benchmark, which ./dev.sh bench html-parse runs beside a browser's.
    pr_harness(html_bench prax::html tests/html_bench.cpp)

    # The mutation benchmark's cases through the C API, which ./dev.sh bench mutation runs beside the shell's.
    pr_harness(mutation_bench prax::html tests/mutation_bench.cpp)
    target_link_libraries(mutation_bench PRIVATE prax::css)

    # The style benchmark's cases through the C API, which ./dev.sh bench restyle runs beside the shell's.
    pr_harness(style_bench prax::html tests/style_bench.cpp)
    target_link_libraries(style_bench PRIVATE prax::css prax::layout)
    target_link_libraries(style_bench PRIVATE prax::text_harfbuzz)
    target_compile_definitions(style_bench PRIVATE PR_FONTS_DIR="${PROJECT_SOURCE_DIR}/third_party/fonts")

    # What a frame costs after each kind of change, and loading a page in pieces, which ./dev.sh bench frame runs.
    pr_harness(frame_bench prax::html tests/frame_bench.cpp)
    target_link_libraries(frame_bench PRIVATE prax::css  prax::layout)
    target_link_libraries(frame_bench PRIVATE prax::text_harfbuzz)
    target_compile_definitions(frame_bench PRIVATE PR_FONTS_DIR="${PROJECT_SOURCE_DIR}/third_party/fonts")
    pr_harness(list_bench prax::html tests/list_bench.cpp)
    target_link_libraries(list_bench PRIVATE prax::css prax::layout)
    target_link_libraries(list_bench PRIVATE prax::text_harfbuzz)
    target_compile_definitions(list_bench PRIVATE PR_FONTS_DIR="${PROJECT_SOURCE_DIR}/third_party/fonts")

    # Printing a long generated document and writing it as PDF and SVG, which ./dev.sh bench print runs.
    pr_harness(print_bench prax::html tests/print_bench.cpp)
    target_link_libraries(print_bench PRIVATE prax::compress_select prax::draw prax::draw_select
                                              prax::compress prax::layout)
    target_link_libraries(print_bench PRIVATE prax::text_harfbuzz)
    target_compile_definitions(print_bench PRIVATE PR_FONTS_DIR="${PROJECT_SOURCE_DIR}/third_party/fonts")

    # The selector benchmark's cases through the C API, which ./dev.sh bench selectors runs beside the shell's.
    pr_harness(selector_bench prax::html tests/selector_bench.cpp)

    pr_module_tests(html_quickjs
        quickjs/tests/test_agents_quickjs.cpp
        quickjs/tests/test_collection_quickjs.cpp
        quickjs/tests/test_html_quickjs_c.c
        quickjs/tests/test_lifetime_quickjs.cpp
        quickjs/tests/test_sandbox_quickjs.cpp
        quickjs/tests/test_secure_context_quickjs.cpp
        quickjs/tests/test_style_quickjs.cpp
        quickjs/tests/test_windows_quickjs.cpp
    )
    # test_agents_quickjs runs agents on their own threads.
    find_package(Threads REQUIRED)
    target_link_libraries(html_quickjs_tests PRIVATE prax::canvas_quickjs prax::charset_quickjs prax::css_quickjs
                                                     prax::core_quickjs_cpp prax::fetch_quickjs prax::xhr_quickjs
                                                     prax::dom prax::dom_quickjs prax::fetch prax::html prax::net
                                                     prax::svg_quickjs prax::mathml_quickjs prax::url_quickjs
                                                     prax::webidl_quickjs_cpp Threads::Threads)
    target_link_libraries(html_quickjs_tests PRIVATE prax::net_null)
    target_compile_definitions(html_quickjs_tests PRIVATE PR_FONTS_DIR="${PR_TEST_FONTS_DIR}")
    pr_add_test(html_js_timers COMMAND pr_shell --html ${CMAKE_CURRENT_SOURCE_DIR}/tests/timers.html
                PASS "timer host tests passed" TIMEOUT 10)
endif()
