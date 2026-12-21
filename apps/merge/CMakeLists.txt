# Prax Merge: comparisons and three-way merges of files, as Git's difftool and mergetool and Perforce's P4DIFF and
# P4MERGE run them, in a window of the platform. Its command line and the merge of its files are a library of their
# own, which the application and the tests link.
add_library(merge_model STATIC merge.cpp)
target_include_directories(merge_model PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(merge_model PUBLIC prax::file prax::core_cpp PRIVATE prax::text_diff pr_warnings)

pr_app(merge main.cpp FONT_BUNDLES NotoMono)
target_link_libraries(merge PRIVATE prax::compress_select prax::image_select merge_model prax::layout
                                    prax::app prax::app_select prax::gpu prax::gpu_select
                                    prax::draw prax::draw_display prax::draw_select
                                    prax::command prax::components_kit prax::draw_glyph_bitmap prax::draw_glyph_svg prax::texture
                                    prax::text_editor prax::font_bundle prax::syntax prax::text
                                    prax::ui prax::task)
target_link_libraries(merge PRIVATE prax::font_select)
target_link_libraries(merge PRIVATE prax::text_select)
target_link_libraries(merge PRIVATE prax::task_select)
target_link_libraries(merge PRIVATE prax::file prax::file_select prax::resource_select)
target_link_libraries(merge PRIVATE prax::syntax_select)
target_link_libraries(merge PRIVATE prax::app_host prax::command prax::net_select)

if (PR_DEVELOP)
    pr_module_tests(merge_model tests/test_merge.cpp)
    target_link_libraries(merge_model_tests PRIVATE prax::file harness_files)
endif()
