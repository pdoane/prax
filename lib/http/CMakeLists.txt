# HTTP: the client's interface, the enabled backends, their selector, and a server of HTTP/1.1 over a listener of
# lib/net.
pr_library(http INCLUDE include
    src/http.cpp
    src/http_server.cpp
)
target_link_libraries(pr_http PUBLIC prax::net prax::tls PRIVATE prax::core_cpp)

# What the backends share: the rules for a request.
pr_backend_shared(http request SOURCES backends/shared/src/http_shared_request.cpp LINK prax::http prax::url)

# Prax's own client, over lib/net and lib/tls.
pr_backend(http builtin SHARED request INCLUDE backends/builtin/include SOURCES backends/builtin/src/http_builtin.cpp
    LINK prax::url)

# Android's own client, in Java.
pr_backend(http android SHARED request INCLUDE backends/android/include SOURCES backends/android/src/http_android.cpp
    LINK prax::url)
if (TARGET pr_http_android)
    pr_java_sources(pr_http_android
        backends/android/java/org/prax/http/HttpConnection.java
        backends/android/java/org/prax/http/HttpSource.java
    )
endif()

# The HTTP client selector, which only programs link.
pr_select(http INCLUDE select/include SOURCES select/src/http_select.cpp)

# Its tests run over the platform's sockets (lib/net).
if (PR_DEVELOP AND PR_NET_SOCKETS)
    pr_net_tests(http_tests JAVA tests/test_http.cpp tests/test_http_c.c tests/test_http_server.cpp)
    target_link_libraries(http_tests PRIVATE prax::http prax::tls)
    target_link_libraries(http_tests PRIVATE prax::tls_select)
    target_link_libraries(http_tests PRIVATE prax::http_builtin prax::http_select)
endif()
