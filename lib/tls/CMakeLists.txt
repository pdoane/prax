# TLS: the interface, the backends that the build enables, and their selector.
pr_library(tls INCLUDE include
    src/tls.cpp
    src/tls_prelude.cpp
)
target_link_libraries(pr_tls PUBLIC prax::net PRIVATE prax::core_cpp)

# What verifies a server for a backend, of any module, that connects by Android's Java classes.
if (PR_ANDROID)
    pr_java_sources(pr_tls platform/android/java/org/prax/tls/Trust.java)
endif()

# What the backends that run an engine over a transport share: Android's, OpenSSL's and SChannel's.
pr_backend_shared(tls engine SOURCES backends/shared/src/tls_shared.cpp LINK prax::tls)

pr_backend(tls android SHARED engine INCLUDE backends/android/include SOURCES backends/android/src/tls_android.cpp
    LINK prax::net)
if (TARGET pr_tls_android)
    pr_java_sources(pr_tls_android backends/android/java/org/prax/tls/TlsEngine.java)
endif()

pr_backend(tls apple INCLUDE backends/apple/include SOURCES backends/apple/src/tls_apple.cpp
    LINK "-framework Network" "-framework Security" "-framework CoreFoundation")

pr_backend(tls schannel SHARED engine INCLUDE backends/schannel/include SOURCES backends/schannel/src/tls_schannel.cpp
    LINK secur32 crypt32)

# The OpenSSL backend is written against OpenSSL 3.
if (PR_TLS_OPENSSL)
    find_package(OpenSSL 3...<4 REQUIRED)
endif()
pr_backend(tls openssl SHARED engine INCLUDE backends/openssl/include SOURCES backends/openssl/src/tls_openssl.cpp
    LINK OpenSSL::SSL OpenSSL::Crypto)

# The TLS selector, which only programs link.
pr_select(tls INCLUDE select/include SOURCES select/src/tls_select.cpp)

# Its unit tests run over the null network, with a backend of their own.
if (PR_DEVELOP AND PR_NET_NULL)
    pr_module_tests(tls tests/test_tls_prelude.cpp)
    target_link_libraries(tls_tests PRIVATE prax::net prax::net_null)
endif()

# Its backends' tests run over the platform's sockets (lib/net).
if (PR_DEVELOP AND PR_NET_SOCKETS)
    pr_net_tests(tls_network_tests JAVA tests/test_tls.cpp tests/test_tls_c.c)
    target_link_libraries(tls_network_tests PRIVATE prax::tls)
    target_link_libraries(tls_network_tests PRIVATE prax::tls_select)
endif()
