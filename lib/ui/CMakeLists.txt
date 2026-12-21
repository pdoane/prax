# Immediate-mode interaction over layout trees.
pr_library(ui INCLUDE include
    src/ui.cpp
    src/ui_builder.cpp
    src/ui_command.cpp
    src/ui_text_edit.cpp
    src/ui_text_view.cpp
    src/ui_virtual_list.cpp
)
target_link_libraries(pr_ui PUBLIC prax::app prax::color prax::command prax::draw prax::draw_display prax::font
                             prax::geom prax::layout prax::locale prax::path prax::semantic prax::text prax::text_edit
                             prax::text_view prax::texture
    PRIVATE prax::core_cpp)

# lib/ui's C++ layer: group recipes as types, for the component libraries written in C++, and elements styled by
# chained calls.
pr_library(ui_cpp INCLUDE cpp/include)
target_link_libraries(pr_ui_cpp INTERFACE prax::ui prax::app prax::color prax::font prax::layout prax::path
                                           prax::texture prax::core_cpp)

if (PR_DEVELOP)
    pr_module_tests(ui
        tests/test_ui.cpp
        tests/test_ui_c.c
        tests/test_ui_text_edit.cpp
        tests/test_ui_element.cpp
        tests/test_ui_selection.cpp
        tests/test_ui_semantic.cpp
        tests/test_ui_virtual_list.cpp
    )
    target_link_libraries(ui_tests PRIVATE prax::app prax::draw prax::font prax::layout prax::semantic prax::text
                                           prax::text_edit prax::ui_cpp)
    target_link_libraries(ui_tests PRIVATE prax::text_builtin)
    target_link_libraries(ui_tests PRIVATE test_files)
    target_compile_definitions(ui_tests PRIVATE PR_FONTS_DIR="${PR_TEST_FONTS_DIR}")
endif()
