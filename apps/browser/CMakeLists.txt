# The browser: a tabbed web browser, whose pages' scripts run, rendered through lib/layout, inside chrome built with
# Studio Kit. Its addresses, favorites, history, frames' statistics, what a tab publishes, and the test of whether a
# frame must render are a library of their own, which the application and the tests link.
add_library(browser_model STATIC address.cpp favorites.cpp frame_state.cpp history.cpp pdf_navigation.cpp profile.cpp
                                   statistics.cpp tab_info.cpp)
target_include_directories(browser_model PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(browser_model PUBLIC prax::app prax::date_time prax::draw prax::file prax::html prax::json
                                           prax::layout prax::components_kit prax::core_cpp prax::pdf
                                    PRIVATE prax::url pr_warnings)

pr_app(browser main.cpp browser.cpp chrome.cpp commands.cpp icons.cpp semantics.cpp tab.cpp)
target_link_libraries(browser PRIVATE prax::compress_select prax::image_select prax::gpu_select
                                      prax::app_select prax::texture prax::date_time browser_model
                                      prax::draw prax::draw_cpu prax::draw_display prax::draw_select
                                      prax::draw_writer_select
                                      prax::locale
                                      prax::app
                                      prax::html_js prax::draw_glyph_bitmap prax::draw_glyph_svg
                                      prax::components_kit prax::command prax::ui
                                      prax::text prax::font
                                      prax::audio prax::gpu prax::image prax::media
                                      prax::compress prax::fetch prax::fetch_select prax::html prax::css prax::dom prax::layout
                                      prax::net prax::http prax::tls prax::storage prax::cache prax::pdf
                                      prax::semantic prax::task prax::core_cpp)
target_link_libraries(browser PRIVATE prax::font_select)
target_link_libraries(browser PRIVATE prax::media_select)
target_link_libraries(browser PRIVATE prax::file prax::file_select)
target_link_libraries(browser PRIVATE prax::audio_select)
target_link_libraries(browser PRIVATE prax::text_select)
target_link_libraries(browser PRIVATE prax::tls_select)
target_link_libraries(browser PRIVATE prax::clock prax::net_select)
target_link_libraries(browser PRIVATE prax::http_select)
target_link_libraries(browser PRIVATE prax::task_select)
target_link_libraries(browser PRIVATE prax::app_host prax::command)
target_link_libraries(browser PRIVATE prax::fetch)

if (PR_DEVELOP)
    pr_module_tests(browser_model tests/test_address.cpp tests/test_favorites.cpp tests/test_frame_state.cpp
                                  tests/test_history.cpp tests/test_pdf_navigation.cpp tests/test_statistics.cpp
                                  tests/test_tab_info.cpp)
    target_link_libraries(browser_model_tests PRIVATE kit_fixture prax::components_kit prax::date_time)
    target_link_libraries(browser_model_tests PRIVATE harness_codecs harness_files prax::pdf)
    # The tests' own directory, as an absolute path: __FILE__ is relative under a compiler cache with a base directory,
    # as CI's is. The tests write their pictures, for a person to look at, to the build's directory.
    target_compile_definitions(browser_model_tests PRIVATE BROWSER_TESTS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests"
                                                           BROWSER_TESTS_OUTPUT_DIR="${CMAKE_CURRENT_BINARY_DIR}")
endif()
