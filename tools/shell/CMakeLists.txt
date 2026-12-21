# The shell, and what hosts pages for it and for the viewer: the JS bindings' programs.
# Local HTML pages and WPT's, fetched as a browser fetches them, run and rendered: what pr_shell and the viewer
# host pages with.
# Captured pages answered in place of the network: what pr_shell and the viewer serve captures with.
add_library(capture_fetcher STATIC capture_fetcher.cpp)
target_include_directories(capture_fetcher PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(capture_fetcher PUBLIC prax::fetch prax::net
                                      PRIVATE harness prax::json prax::url prax::core pr_warnings)

add_library(page_host STATIC page_host.cpp script_engine.cpp server_control.cpp)
target_include_directories(page_host PUBLIC ${PROJECT_SOURCE_DIR})
pr_font_bundle_resources(page_host Standard14 Complete)
target_link_libraries(page_host PUBLIC prax::compress_select prax::date_time prax::image_select prax::texture prax::app
                                       prax::audio
                                       prax::draw prax::draw_writer_select prax::layout
                                       prax::media
                                PRIVATE capture_fetcher prax::app prax::app_select prax::html_js harness
                                        prax::font_bundle
                                        prax::css prax::fetch prax::fetch_select prax::font
                                        prax::html prax::tls prax::url prax::json
                                        pr_warnings)
target_link_libraries(page_host PRIVATE prax::audio_memory)
target_link_libraries(page_host PRIVATE prax::tls_select)
target_link_libraries(page_host PRIVATE prax::net_null prax::net_select)
target_link_libraries(page_host PRIVATE prax::http_select)
target_link_libraries(page_host PRIVATE prax::task_select)
target_link_libraries(page_host PUBLIC prax::semantic PRIVATE prax::http prax::storage prax::net prax::task
                                                               prax::dom prax::dom_js)
target_link_libraries(page_host PRIVATE prax::file harness_files harness_resources)
if(WIN32)
    # The server's control (server_control.cpp) reaches the server over Winsock and lists the process's connections.
    target_link_libraries(page_host PRIVATE ws2_32 iphlpapi)
endif()

add_executable(pr_shell shell.cpp)
target_link_libraries(pr_shell PRIVATE prax::gpu_select harness_png harness_streams page_host
                                       prax::draw prax::draw_cpu prax::draw_writer_select
                                       prax::audio prax::layout prax::media prax::text prax::font prax::compress
                                       prax::compress_select prax::image prax::image_select prax::draw_glyph_bitmap prax::draw_glyph_svg
                                       draw_compare harness pr_warnings)
target_link_libraries(pr_shell PRIVATE prax::font_select)
target_link_libraries(pr_shell PRIVATE prax::semantic)
target_link_libraries(pr_shell PRIVATE prax::media_select)
target_link_libraries(pr_shell PRIVATE prax::audio_memory prax::audio_select)
target_link_libraries(pr_shell PRIVATE prax::text_select)
target_link_libraries(pr_shell PRIVATE prax::task_select)

# The renderer that lib/draw's selector creates for the platform's device, which pr_shell renders with when asked.
add_library(device_render STATIC device_render.cpp)
target_include_directories(device_render PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(device_render PUBLIC prax::gpu_select prax::draw prax::texture prax::image prax::compress
                                    PRIVATE prax::draw_select prax::gpu prax::draw_glyph_bitmap prax::draw_glyph_svg harness_clock
                                            pr_warnings)
target_link_libraries(pr_shell PRIVATE device_render)
target_link_libraries(pr_shell PRIVATE prax::file harness_files)
