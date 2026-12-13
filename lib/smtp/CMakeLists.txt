# SMTP: clients for submission servers, which sign in and send messages to their recipients.
pr_library(smtp INCLUDE include
    src/smtp.cpp
    src/smtp_starttls.cpp
)
target_link_libraries(pr_smtp PUBLIC prax::core prax::net prax::sasl prax::tls PRIVATE prax::core_cpp)

# The tests script their own server over the null network's stream pairs.
if (PR_DEVELOP AND PR_NET_NULL)
    pr_module_tests(smtp
        tests/test_smtp.cpp
        tests/test_smtp_c.c
    )
    target_link_libraries(smtp_tests PRIVATE)
    target_link_libraries(smtp_tests PRIVATE prax::net_null)
endif()
