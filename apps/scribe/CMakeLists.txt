# Scribe: Studio's text editor in a window, whose operations are commands of lib/command.
# Its interface is a library of its own, which the application and the tests of its interface share.
add_library(scribe_editor STATIC scribe.cpp)
target_include_directories(scribe_editor PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(scribe_editor PUBLIC prax::app prax::file prax::process prax::syntax prax::command
                                           prax::components_kit prax::terminal prax::text_editor prax::layout prax::ui
                                           prax::core_cpp
                                    PRIVATE pr_warnings prax::color)
target_link_libraries(scribe_editor PUBLIC prax::clock)
target_link_libraries(scribe_editor PRIVATE prax::process_select)
target_link_libraries(scribe_editor PRIVATE prax::syntax_select)
# The tests of the languages' colors run where the build includes tree-sitter's languages.
if (TARGET pr_syntax_treesitter)
    target_compile_definitions(scribe_editor PUBLIC SCRIBE_HAS_TREESITTER)
endif()

pr_app(scribe main.cpp FONT_BUNDLES NotoMono NerdFontSymbols)
target_link_libraries(scribe PRIVATE prax::compress_select prax::image_select scribe_editor prax::app prax::app_select
                                     prax::gpu prax::gpu_select prax::layout prax::task
                                     prax::draw prax::draw_display prax::draw_select
                                     prax::components_kit
                                     prax::draw_glyph_bitmap prax::draw_glyph_svg prax::texture prax::font_bundle
                                     prax::text prax::ui)
target_link_libraries(scribe PRIVATE prax::font_select)
target_link_libraries(scribe PRIVATE prax::file_select)
target_link_libraries(scribe PRIVATE prax::text_select)
target_link_libraries(scribe PRIVATE prax::app_host prax::command prax::net_select)
target_link_libraries(scribe PRIVATE prax::task_select)
target_link_libraries(scribe PRIVATE prax::resource_select)

if (PR_DEVELOP)
    pr_module_tests(scribe_editor tests/test_scribe.cpp)
    target_link_libraries(scribe_editor_tests PRIVATE kit_fixture prax::font prax::layout prax::process prax::text
                                                      prax::ui prax::url)
    target_link_libraries(scribe_editor_tests PRIVATE prax::process_select)
    target_link_libraries(scribe_editor_tests PRIVATE prax::file harness_files)
endif()
