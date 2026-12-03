# HEIF: the images of a file, their properties and derivations, and the image sequence of a movie.
pr_library(heif INCLUDE include
    src/heif.cpp
)
target_link_libraries(pr_heif PUBLIC prax::core prax::isobmff PRIVATE prax::core_cpp)

if (PR_DEVELOP)
    pr_module_tests(heif
        tests/test_heif.cpp
        tests/test_heif_c.c
    )
endif()
