# HTTP: the client's interface, the enabled backend, which runs HTTP/1.1 over lib/net and lib/tls, its selector, and a
# server of HTTP/1.1 over a listener of lib/net.
pr_library(http INCLUDE include
    src/http.cpp
    src/http_server.cpp
)
target_link_libraries(pr_http PUBLIC prax::net prax::tls PRIVATE prax::core_cpp)

pr_backend(http builtin INCLUDE backends/builtin/include SOURCES backends/builtin/src/http_builtin.cpp LINK prax::url)

# The HTTP client selector, which only programs link.
pr_select(http INCLUDE select/include SOURCES select/src/http_select.cpp)

# Its tests run over the platform's sockets (lib/net).
if (PR_DEVELOP AND PR_NET_SOCKETS)
    pr_net_tests(http_tests tests/test_http.cpp tests/test_http_c.c tests/test_http_server.cpp)
    target_link_libraries(http_tests PRIVATE prax::http prax::tls)
    target_link_libraries(http_tests PRIVATE prax::tls_select)
    target_link_libraries(http_tests PRIVATE prax::http_builtin prax::http_select)
endif()
