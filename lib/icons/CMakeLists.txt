# Icons: a collection of glyphs as SVG path data on a grid of 24 units, most derived from Lucide's, which component
# libraries and lib/ui's elements draw.
pr_library(icons INCLUDE include
    src/icon.cpp
)
target_link_libraries(pr_icons PUBLIC prax::core)

if (PR_DEVELOP)
    pr_module_tests(icons tests/test_icon.cpp)
    target_link_libraries(icons_tests PRIVATE prax::path)
endif()
