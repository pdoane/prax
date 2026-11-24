# The visibility buffer frame renderer: the passes that draw a frame's views of its contents on a device with
# bindless, built on lib/render's public headers alone.
pr_library(render_visbuffer INCLUDE include src/render_visbuffer.cpp)
# The renderer's passes compiled with lib/render's own set, which a renderer created with no shaders draws with.
_pr_render_visbuffer_passes(pr_render_visbuffer pr_render PRIVATE)
target_link_libraries(pr_render_visbuffer PUBLIC prax::core prax::camera prax::gpu prax::render PRIVATE prax::core_cpp)

if (PR_DEVELOP)
    pr_module_tests(render_visbuffer tests/test_render_visbuffer.cpp tests/test_render_visbuffer_c.c)
    target_link_libraries(render_visbuffer_tests PRIVATE prax::gpu_select prax::render prax::render_forward prax::render_gbuffer
        render_gbuffer_wide_shaders)
endif()
