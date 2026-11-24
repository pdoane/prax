# TIFF: the first image of a file, in strips, uncompressed or compressed by LZW, Deflate or PackBits.
pr_library(tiff INCLUDE include
    src/tiff.cpp
)
target_link_libraries(pr_tiff PUBLIC prax::core PRIVATE prax::core_cpp prax::deflate)

if (PR_DEVELOP)
    pr_module_tests(tiff
        tests/test_tiff.cpp
        tests/test_tiff_c.c
    )
    target_link_libraries(tiff_tests PRIVATE prax::deflate)
endif()
