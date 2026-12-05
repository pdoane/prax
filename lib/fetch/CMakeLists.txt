# Fetch: the interface, the backends that the build turns on, and its QuickJS layer.
pr_library(fetch INCLUDE include
    src/fetch.cpp
    src/fetch_api.cpp
    src/fetch_blob.cpp
    src/fetch_intercept.cpp
    src/fetch_load.cpp
)
target_link_libraries(pr_fetch PUBLIC prax::net prax::http prax::compress prax::mime prax::storage PRIVATE
                                      prax::core_cpp prax::url)

pr_backend(fetch builtin INCLUDE backends/builtin/include SOURCES
    backends/builtin/src/fetch_builtin.cpp
    backends/builtin/src/fetch_cache.cpp LINK prax::mime prax::url)
# The fetch network selector, which only programs link.
pr_select(fetch INCLUDE select/include SOURCES select/src/fetch_select.cpp)

# The Fetch Standard in lib/js.
pr_library(fetch_js INCLUDE js/include
    js/src/fetch_blob_js.cpp
    js/src/fetch_js.cpp
)
target_link_libraries(pr_fetch_js PUBLIC prax::fetch prax::js prax::dom_js
                                  PRIVATE prax::core_cpp prax::dom prax::url prax::url_js prax::webidl_js
                                          prax::webidl_js_cpp)

pr_library(fetch_quickjs INCLUDE quickjs/include
    quickjs/src/fetch_blob_quickjs.cpp
    quickjs/src/fetch_quickjs.cpp
)
target_link_libraries(pr_fetch_quickjs PUBLIC prax::fetch prax::quickjs PRIVATE prax::charset prax::dom
                                       prax::dom_quickjs prax::url prax::url_quickjs prax::webidl_quickjs_cpp
                                       prax::core_quickjs_cpp)

if (PR_DEVELOP)
    pr_module_tests(fetch
        tests/test_fetch_api.cpp
        tests/test_fetch_api_c.c
    )
endif()

# The tests of fetching run over the platform's sockets (lib/net).
if (PR_DEVELOP AND PR_NET_SOCKETS)
    pr_net_tests(fetch_network_tests tests/test_fetch.cpp tests/test_fetch_c.c tests/test_fetch_intercept.cpp)
    target_link_libraries(fetch_network_tests PRIVATE prax::compress_select prax::fetch prax::fetch_select prax::http
                                                      prax::storage)
    target_link_libraries(fetch_network_tests PRIVATE prax::net_null)
    target_link_libraries(fetch_network_tests PRIVATE prax::http_select)
    target_link_libraries(fetch_network_tests PRIVATE prax::task_builtin)
    target_link_libraries(fetch_network_tests PRIVATE prax::fetch_builtin)
    target_compile_definitions(fetch_network_tests PRIVATE PR_FETCH_TEST_DIR="${CMAKE_CURRENT_BINARY_DIR}/fetch_tests_files")
endif()
