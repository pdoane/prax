# DNS: domain name records, the resolvers that the build enables, and their selector.
pr_library(dns INCLUDE include
    src/dns.cpp
)
target_link_libraries(pr_dns PUBLIC prax::core PRIVATE prax::core_cpp)

# Code shared by resolvers that exchange DNS messages: building queries and parsing answer records.
pr_backend_shared(dns message SOURCES backends/shared/src/dns_shared_message.cpp LINK prax::dns)

# Code shared by resolvers whose system call blocks until the answer: the threads that make the calls.
pr_backend_shared(dns blocking SOURCES backends/shared/src/dns_shared_blocking.cpp
    LINK prax::dns prax::dns_message prax::net)

pr_backend(dns android SHARED message blocking INCLUDE backends/android/include
    SOURCES backends/android/src/dns_android.cpp LINK PUBLIC prax::net PRIVATE android)
pr_backend(dns apple SHARED message INCLUDE backends/apple/include SOURCES backends/apple/src/dns_apple.cpp
    LINK PUBLIC prax::net)
pr_backend(dns windows SHARED message INCLUDE backends/windows/include SOURCES backends/windows/src/dns_windows.cpp
    LINK PUBLIC prax::net PRIVATE dnsapi)
pr_backend(dns posix SHARED message blocking INCLUDE backends/posix/include
    SOURCES backends/posix/src/dns_posix.cpp LINK PUBLIC prax::net)
if (TARGET pr_dns_posix AND PR_POSIX_RESOLVER_LIBRARY)
    target_link_libraries(pr_dns_posix PRIVATE ${PR_POSIX_RESOLVER_LIBRARY})
endif()
pr_backend(dns https SHARED message INCLUDE backends/https/include SOURCES backends/https/src/dns_https.cpp
    LINK PUBLIC prax::http PRIVATE prax::net)

# The resolver selector, which only programs link.
pr_select(dns INCLUDE select/include SOURCES select/src/dns_select.cpp LINK prax::http prax::net)

# The tests run over the platform's sockets (lib/net), against tools/harness/net_peer.py's DNS-over-HTTPS server.
if (PR_DEVELOP AND PR_NET_SOCKETS)
    pr_net_tests(dns_tests
        tests/test_dns.cpp
        tests/test_dns_c.c
        backends/shared/tests/test_dns_shared_message.cpp
    )
    target_link_libraries(dns_tests PRIVATE prax::dns prax::dns_message prax::dns_select prax::http_select)
endif()
