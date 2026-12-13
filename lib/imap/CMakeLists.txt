# IMAP: clients for IMAP4rev2 servers, sending commands and parsing responses.
pr_library(imap INCLUDE include
    src/imap.cpp
    src/imap_parser.cpp
    src/imap_read.cpp
    src/imap_response.cpp
)
target_link_libraries(pr_imap PUBLIC prax::core prax::date_time prax::net prax::mime prax::sasl PRIVATE prax::core_cpp)

# The tests script their own server over the null network's stream pairs.
if (PR_DEVELOP AND PR_NET_NULL)
    pr_module_tests(imap
        tests/test_imap.cpp
        tests/test_imap_c.c
        tests/test_imap_response.cpp
    )
    target_link_libraries(imap_tests PRIVATE)
    target_link_libraries(imap_tests PRIVATE prax::net_null)
endif()
