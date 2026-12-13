# SASL: the client side of the authentication mechanisms used by protocols such as IMAP and SMTP.
pr_library(sasl INCLUDE include
    src/sasl.cpp
)
target_link_libraries(pr_sasl PUBLIC prax::core PRIVATE prax::core_cpp prax::digest)

if (PR_DEVELOP)
    pr_module_tests(sasl
        tests/test_sasl.cpp
        tests/test_sasl_c.c
    )
endif()
