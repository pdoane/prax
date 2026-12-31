# WebSockets: the interface, the enabled backend, which runs the WebSocket protocol over lib/net and lib/tls, and its
# selector.
pr_library(websocket INCLUDE include
    src/websocket.cpp
)
target_link_libraries(pr_websocket PUBLIC prax::net prax::tls PRIVATE prax::core_cpp)

pr_backend(websocket builtin INCLUDE backends/builtin/include SOURCES backends/builtin/src/websocket_builtin.cpp
    LINK prax::digest prax::url)

# The WebSocket network selector, which only programs link.
pr_select(websocket INCLUDE select/include SOURCES select/src/websocket_select.cpp)

# Its tests run over the platform's sockets (lib/net).
if (PR_DEVELOP AND PR_NET_SOCKETS)
    pr_net_tests(websocket_tests JAVA tests/test_websocket.cpp tests/test_websocket_c.c)
    target_link_libraries(websocket_tests PRIVATE prax::websocket prax::tls)
    target_link_libraries(websocket_tests PRIVATE prax::tls_select)
    target_link_libraries(websocket_tests PRIVATE prax::websocket_builtin prax::websocket_select)
endif()
