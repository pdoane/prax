# Color: color values and spaces, conversion between them, HDR resolution, gamut mapping, tonal ramps and ICC profiles.
pr_library(color INCLUDE include
    src/color.cpp
    src/color_profile.cpp
    src/color_ramp.cpp
    src/color_space.cpp
    src/color_ycbcr.cpp
)
target_link_libraries(pr_color PUBLIC prax::core prax::geom PRIVATE prax::core_cpp)

if (PR_DEVELOP)
    pr_module_tests(color
        tests/test_color_c.c
        tests/test_color_profile.cpp
        tests/test_color_ramp.cpp
        tests/test_color_space.cpp
        tests/test_color_ycbcr.cpp
    )
endif()
