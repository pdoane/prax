# Text editor: documents of files in windowed views, colored by their syntax, with the commands of a code editor and
# the language servers of their languages.
pr_library(text_editor INCLUDE include
    src/text_editor.cpp
    src/text_editor_debug.cpp
    src/text_editor_diff.cpp
    src/text_editor_server.cpp
    src/text_editor_style.cpp
)
target_link_libraries(pr_text_editor PUBLIC prax::clock prax::app prax::file prax::layout prax::process prax::command
                                            prax::syntax prax::text prax::text_diff prax::text_edit prax::text_view prax::ui
                                     PRIVATE prax::core_cpp prax::color prax::dap prax::lsp prax::mime)

if (PR_DEVELOP)
    pr_module_tests(text_editor
        tests/test_text_editor.cpp
        tests/test_text_editor_c.c
    )
    target_link_libraries(text_editor_tests PRIVATE kit_fixture prax::app prax::layout prax::text prax::ui
                                                    prax::command prax::components_kit prax::syntax prax::process)
    target_link_libraries(text_editor_tests PRIVATE prax::process_select)
    target_link_libraries(text_editor_tests PRIVATE prax::file harness_files test_files)
    pr_test_directories(text_editor_tests TEXT_EDITOR_TESTS_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_definitions(text_editor_tests PRIVATE TEXT_EDITOR_TESTS_PYTHON="${Python3_EXECUTABLE}")
    if (TARGET pr_syntax_treesitter)
        target_compile_definitions(text_editor_tests PRIVATE TEXT_EDITOR_TESTS_HAVE_TREESITTER)
        target_link_libraries(text_editor_tests PRIVATE prax::syntax_treesitter)
    endif()
endif()
