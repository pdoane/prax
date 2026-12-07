# The ISO base media file format: boxes, movies and their samples, movie fragments, and the items of a meta box.
pr_library(isobmff INCLUDE include
    src/isobmff.cpp
)
target_link_libraries(pr_isobmff PUBLIC prax::core PRIVATE prax::core_cpp)

if (PR_DEVELOP)
    pr_module_tests(isobmff
        tests/test_isobmff.cpp
        tests/test_isobmff_c.c
    )
endif()
