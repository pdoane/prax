# Forma: the widgets of a design system for applications, over lib/ui's elements.
pr_library(forma INCLUDE include
    src/forma.cpp
    src/forma_accordion.cpp
    src/forma_alert.cpp
    src/forma_attachment.cpp
    src/forma_avatar.cpp
    src/forma_badge.cpp
    src/forma_breadcrumb.cpp
    src/forma_bubble.cpp
    src/forma_button.cpp
    src/forma_button_group.cpp
    src/forma_calendar.cpp
    src/forma_card.cpp
    src/forma_carousel.cpp
    src/forma_chart.cpp
    src/forma_checkbox.cpp
    src/forma_code_field.cpp
    src/forma_collapsible.cpp
    src/forma_combobox.cpp
    src/forma_command.cpp
    src/forma_date_picker.cpp
    src/forma_context_menu.cpp
    src/forma_dialog.cpp
    src/forma_empty.cpp
    src/forma_field.cpp
    src/forma_hover_card.cpp
    src/forma_icon.cpp
    src/forma_input_group.cpp
    src/forma_item.cpp
    src/forma_kbd.cpp
    src/forma_list.cpp
    src/forma_marker.cpp
    src/forma_menu.cpp
    src/forma_menubar.cpp
    src/forma_message.cpp
    src/forma_message_scroller.cpp
    src/forma_navigation_menu.cpp
    src/forma_number_field.cpp
    src/forma_pagination.cpp
    src/forma_popover.cpp
    src/forma_progress.cpp
    src/forma_questionnaire.cpp
    src/forma_radio_group.cpp
    src/forma_registry.cpp
    src/forma_reorder.cpp
    src/forma_scroll_area.cpp
    src/forma_segmented.cpp
    src/forma_resizable.cpp
    src/forma_select.cpp
    src/forma_separator.cpp
    src/forma_sheet.cpp
    src/forma_sidebar.cpp
    src/forma_skeleton.cpp
    src/forma_slider.cpp
    src/forma_spinner.cpp
    src/forma_switch.cpp
    src/forma_table.cpp
    src/forma_tabs.cpp
    src/forma_text.cpp
    src/forma_text_area.cpp
    src/forma_text_field.cpp
    src/forma_text_input.cpp
    src/forma_title_bar.cpp
    src/forma_toast.cpp
    src/forma_toggle.cpp
    src/forma_toggle_group.cpp
    src/forma_tooltip.cpp
    src/forma_trace.cpp
    src/forma_tree.cpp
)
target_link_libraries(pr_forma PUBLIC prax::ui prax::layout prax::app prax::color prax::command prax::icons
                                          prax::intl prax::date_time prax::texture
                                          PRIVATE prax::core_cpp prax::draw prax::locale prax::path prax::semantic
                                                  prax::ui_cpp)

if (PR_DEVELOP)
    pr_module_tests(forma
        tests/test_forma.cpp
        tests/test_forma_c.c
    )
    target_link_libraries(forma_tests PRIVATE prax::date_time prax::font prax::layout prax::semantic
                                                         prax::text prax::ui_cpp)
    target_link_libraries(forma_tests PRIVATE prax::text_builtin)
    target_link_libraries(forma_tests PRIVATE test_files)
    target_compile_definitions(forma_tests PRIVATE PR_FONTS_DIR="${PR_TEST_FONTS_DIR}")
endif()
