# Kit: the widgets of the Studio design system, over lib/ui and lib/layout.
pr_library(components_kit INCLUDE include
    src/kit.cpp
    src/kit_box.cpp
    src/kit_button.cpp
    src/kit_choice.cpp
    src/kit_collection.cpp
    src/kit_color.cpp
    src/kit_command.cpp
    src/kit_data.cpp
    src/kit_image.cpp
    src/kit_timeline.cpp
    src/kit_dock.cpp
    src/kit_graph.cpp
    src/kit_icon.cpp
    src/kit_input.cpp
    src/kit_menu.cpp
    src/kit_panel.cpp
    src/kit_profile.cpp
    src/kit_text.cpp
    src/kit_theme.cpp
    src/kit_title_bar.cpp
    src/kit_window.cpp
)
target_link_libraries(pr_components_kit PUBLIC prax::command prax::icons prax::texture prax::app prax::ui
                                               prax::layout prax::path
                                               prax::draw
                                               prax::text prax::text_edit
                                               prax::geom prax::font prax::color
                                        PRIVATE prax::core_cpp prax::ui_cpp prax::unicode)

if (PR_DEVELOP)
    pr_module_tests(components_kit
        tests/test_kit.cpp
        tests/test_kit_c.c
        tests/test_kit_choice.cpp
        tests/test_kit_collection.cpp
        tests/test_kit_color.cpp
        tests/test_kit_command.cpp
        tests/test_kit_data.cpp
        tests/test_kit_image.cpp
        tests/test_kit_timeline.cpp
        tests/test_kit_dock.cpp
        tests/test_kit_graph.cpp
        tests/test_kit_input.cpp
        tests/test_kit_text.cpp
        tests/test_kit_semantic.cpp
        tests/test_kit_menu.cpp
        tests/test_kit_profile.cpp
        tests/test_kit_title_bar.cpp
    )
    target_link_libraries(components_kit_tests PRIVATE prax::command prax::gpu_select prax::texture kit_fixture
                                                       prax::path prax::app
                                                       prax::text_edit
                                                       prax::text
                                                       prax::draw
                                                       prax::layout prax::ui prax::ui_cpp prax::color prax::gpu)
    target_link_libraries(components_kit_tests PRIVATE prax::draw_cpu)
    target_link_libraries(components_kit_tests PRIVATE prax::semantic)
    target_link_libraries(components_kit_tests PRIVATE harness_files)
endif()
