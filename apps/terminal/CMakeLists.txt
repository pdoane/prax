# Terminal: the terminals of lib/terminal in tabs, in windows of the platform. The app's interface is a separate
# library, which the application and its tests share.
add_library(terminal_app STATIC terminal_app.cpp)
target_include_directories(terminal_app PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(terminal_app PUBLIC prax::app prax::color prax::compress prax::file prax::font prax::image
                                          prax::process prax::command prax::components_kit prax::terminal prax::ui
                                          prax::core_cpp
                                   PRIVATE prax::layout pr_warnings)
target_link_libraries(terminal_app PUBLIC prax::clock)
target_link_libraries(terminal_app PRIVATE prax::process_select)

pr_app(terminal main.cpp FONT_BUNDLES NotoMono NerdFontSymbols)
target_link_libraries(terminal PRIVATE prax::compress prax::image terminal_app prax::app prax::app_select
                                       prax::gpu prax::gpu_select prax::layout
                                       prax::draw_glyph_bitmap prax::draw_glyph_svg prax::task
                                       prax::draw prax::draw_display prax::draw_select
                                       prax::components_kit prax::texture prax::text prax::ui prax::font_bundle prax::vterm)
target_link_libraries(terminal PRIVATE prax::font_select)
target_link_libraries(terminal PRIVATE prax::file_select)
target_link_libraries(terminal PRIVATE prax::text_select)
target_link_libraries(terminal PRIVATE prax::task_select)
target_link_libraries(terminal PRIVATE prax::app_host prax::command prax::net_select)
target_link_libraries(terminal PRIVATE prax::compress_builtin prax::image_builtin)
target_link_libraries(terminal PRIVATE prax::resource_select)

if (PR_DEVELOP)
    pr_module_tests(terminal_app tests/test_terminal_app.cpp)
    target_link_libraries(terminal_app_tests PRIVATE kit_fixture prax::color prax::layout prax::process prax::ui
                                                     prax::url)
    target_link_libraries(terminal_app_tests PRIVATE prax::process_select)
    target_link_libraries(terminal_app_tests PRIVATE prax::file harness_files)
endif()
