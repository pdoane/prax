# WebP: its container and extended format, its lossy and lossless bitstreams, alpha and animation, decoded to pixels.
pr_library(webp INCLUDE include
    src/vp8.cpp
    src/vp8l.cpp
    src/webp.cpp
    GENERATED webp
    src/vp8_tables.cpp
)
target_link_libraries(pr_webp PUBLIC prax::core PRIVATE prax::core_cpp)

if (PR_DEVELOP)
    pr_module_tests(webp
        tests/test_webp.cpp
        tests/test_webp_c.c
    )
    pr_module_stress(webp tests/stress_webp.cpp)
    target_link_libraries(webp_stress PRIVATE prax::file harness_files)
endif()
