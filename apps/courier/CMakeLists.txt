# Courier: an IMAP email client. Its accounts, drafts and interface form a library shared by the application and its
# tests. lib/mail stores, syncs and sends its mail.
add_library(courier_mail STATIC account.cpp compose.cpp courier.cpp drafts.cpp format.cpp host.cpp html_reader.cpp
    message_list.cpp problems.cpp profile.cpp reader.cpp settings.cpp sidebar.cpp trace.cpp)
target_include_directories(courier_mail PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(courier_mail PUBLIC prax::app prax::compress prax::credential prax::date_time prax::dom prax::fetch
                                          prax::file prax::html prax::http prax::tls
                                          prax::image prax::imap prax::intl prax::json prax::layout prax::locale prax::mail
                                          prax::mime prax::net prax::oauth prax::smtp prax::storage prax::command
                                          prax::components_kit prax::text_editor prax::task prax::text
                                          prax::text_edit prax::texture prax::ui prax::core_cpp
                                   PRIVATE prax::net_null pr_warnings)
target_link_libraries(courier_mail PUBLIC prax::clock)

pr_app(courier main.cpp FONT_BUNDLES NotoMono NerdFontSymbols)
target_link_libraries(courier PRIVATE courier_mail prax::app prax::dns prax::fetch prax::file prax::gpu
                                      prax::file_select prax::http prax::image prax::image_svg prax::layout prax::mail prax::net
                                      prax::oauth prax::storage prax::components_kit
                                      prax::draw_glyph_bitmap prax::draw_glyph_svg prax::task prax::text
                                      prax::texture prax::tls prax::ui prax::credential prax::font_bundle
                                      prax::app_select prax::compress_select prax::credential_select prax::dns_select
                                      prax::draw prax::draw_cpu prax::draw_display
                                      prax::draw_select
                                      prax::fetch_select prax::font_select prax::gpu_select
                                      prax::http_select prax::image_select prax::net_select prax::task_select
                                      prax::text_select prax::tls_select)
target_link_libraries(courier PRIVATE prax::resource_select)
target_link_libraries(courier PRIVATE prax::app_host)

if (PR_DEVELOP AND PR_NET_NULL)
    pr_module_tests(courier_mail tests/test_courier.cpp tests/test_profile.cpp)
    target_link_libraries(courier_mail_tests PRIVATE prax::app_host kit_fixture harness_files harness_draw simulated_disk
                                             prax::app prax::credential prax::css prax::file prax::dom prax::fetch
                                             prax::html
                                             prax::image prax::image_svg prax::imap
                                             prax::mail prax::net_null prax::storage prax::command
                                             prax::text_editor prax::task_select prax::text prax::text_edit
                                             prax::ui)
    target_compile_definitions(courier_mail_tests PRIVATE
        PR_COURIER_TEST_DIR="${CMAKE_CURRENT_BINARY_DIR}/courier_tests_files")

    pr_module_stress(courier_mail tests/stress_courier.cpp)
    target_link_libraries(courier_mail_stress PRIVATE kit_fixture harness_files harness_textures simulated_disk
                                              prax::app prax::credential prax::css prax::file prax::dom prax::fetch
                                              prax::html prax::image prax::image_svg prax::imap prax::mail prax::net_null
                                              prax::storage prax::command prax::text_editor prax::task_select prax::text
                                              prax::text_edit prax::ui)
    target_compile_definitions(courier_mail_stress PRIVATE
        PR_COURIER_TEST_DIR="${CMAKE_CURRENT_BINARY_DIR}/courier_stress_files")
endif()
