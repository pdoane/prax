# Displays: the display shader, which maps what lib/draw renders to a display, and presenters, which render plays into
# a surface's swap chain. They live apart from lib/draw, whose renderers know no surface or swap chain.
pr_library(draw_display INCLUDE include src/draw_display.cpp)
target_link_libraries(pr_draw_display PUBLIC prax::clock prax::draw prax::surface prax::color prax::gpu
                                      PRIVATE prax::image prax::core_cpp)
pr_slang(pr_draw_display src/draw_display.slang VARIABLE kDrawDisplayShaders)

if (PR_DEVELOP)
    pr_module_tests(draw_display tests/test_draw_display.cpp)
    target_link_libraries(draw_display_tests PRIVATE prax::draw prax::gpu prax::gpu_select prax::draw_select)
endif()
