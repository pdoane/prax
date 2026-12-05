# The shell, and what hosts pages for it and for the viewer: the JS bindings' programs.
if (PR_JS)
    # Local HTML pages and WPT's, fetched as a browser fetches them, run and rendered: what pr_shell and the viewer
    # host pages with.
    # Captured pages answered in place of the network: what pr_shell and the viewer serve captures with.
    add_library(capture_fetcher STATIC capture_fetcher.cpp)
    target_include_directories(capture_fetcher PUBLIC ${PROJECT_SOURCE_DIR})
    target_link_libraries(capture_fetcher PUBLIC prax::fetch prax::net
                                          PRIVATE harness prax::json prax::url prax::core pr_warnings)
    target_link_libraries(capture_fetcher PUBLIC prax::fetch)

    add_library(page_host STATIC page_host.cpp server_control.cpp)
    target_include_directories(page_host PUBLIC ${PROJECT_SOURCE_DIR})
    pr_font_bundle_resources(page_host Standard14 Complete)
    target_link_libraries(page_host PUBLIC prax::compress_select prax::image_select prax::texture prax::app prax::audio
                                           prax::draw prax::draw_select prax::layout
                                           prax::media
                                    PRIVATE capture_fetcher prax::core_quickjs_cpp prax::html_quickjs
                                            prax::svg_quickjs prax::mathml_quickjs prax::url_quickjs
                                            prax::xhr_quickjs
                                            prax::charset_quickjs harness prax::font_bundle
                                            prax::css prax::fetch prax::fetch_select prax::font
                                            prax::html prax::tls prax::url prax::json
                                            pr_warnings)
    target_link_libraries(page_host PRIVATE prax::audio_memory)
    target_link_libraries(page_host PRIVATE prax::tls_select)
    target_link_libraries(page_host PRIVATE prax::net_null prax::net_select)
    target_link_libraries(page_host PRIVATE prax::http_select)
    target_link_libraries(page_host PRIVATE prax::task_select)
    target_link_libraries(page_host PRIVATE prax::fetch)
    target_link_libraries(page_host PRIVATE prax::http prax::storage prax::net prax::task)

    add_executable(pr_shell shell.cpp)
    target_link_libraries(pr_shell PRIVATE prax::gpu_select harness_png harness_streams page_host prax::draw_select
                                           prax::audio
                                           prax::draw
                                            prax::layout prax::media prax::text prax::font prax::compress
                                            prax::compress_select prax::image prax::image_select prax::svg
                                           draw_compare harness pr_warnings)
    target_link_libraries(pr_shell PRIVATE prax::font_select)
    target_link_libraries(pr_shell PRIVATE prax::media_select)
    target_link_libraries(pr_shell PRIVATE prax::audio_memory prax::audio_select)
    target_link_libraries(pr_shell PRIVATE prax::text_select)
    target_link_libraries(pr_shell PRIVATE prax::draw_cpu)

    # The fragment renderer on the platform's device, which pr_shell renders with when asked.
    add_library(device_render STATIC device_render.cpp)
    target_include_directories(device_render PUBLIC ${PROJECT_SOURCE_DIR})
    target_link_libraries(device_render PUBLIC prax::gpu_select prax::draw prax::draw_select prax::texture
                                                prax::image prax::compress
                                        PRIVATE prax::gpu prax::svg pr_warnings)
    target_link_libraries(pr_shell PRIVATE device_render)
endif()
