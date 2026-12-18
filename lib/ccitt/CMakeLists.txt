# CCITT fax coding (T.4 and T.6): bilevel images in the one-dimensional, mixed and two-dimensional codings, as PDF's
# CCITTFaxDecode filter and TIFF's fax compressions carry them.
pr_library(ccitt INCLUDE include
    src/ccitt.cpp
)
target_link_libraries(pr_ccitt PUBLIC prax::core PRIVATE prax::core_cpp)

if (PR_DEVELOP)
    pr_module_tests(ccitt
        tests/test_ccitt.cpp
        tests/test_ccitt_c.c
    )
endif()
