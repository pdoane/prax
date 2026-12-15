# Coding: the primitives that the coders of the compression and image format libraries share. Its functions are inline,
# so the libraries that use it link it privately and carry only what they call.
pr_library(coding INCLUDE include)
target_link_libraries(pr_coding INTERFACE prax::core)

if (PR_DEVELOP)
    pr_module_tests(coding
        tests/test_coding_lz.cpp
        tests/test_coding_lz_c.c
        tests/test_coding_mq.cpp
        tests/test_coding_mq_c.c
    )
endif()
