# The deferred frame renderer: the passes that draw a frame's views of its contents on a device with bindless
# through a G-buffer, built on lib/render's public headers alone.
pr_library(render_gbuffer INCLUDE include src/render_gbuffer.cpp)
# The renderer's passes compiled with lib/render's own set and the default layout, which a renderer created with no
# shaders draws with.
_pr_render_gbuffer_passes(pr_render_gbuffer pr_render PRIVATE)
target_link_libraries(pr_render_gbuffer PUBLIC prax::core prax::camera prax::gpu prax::render PRIVATE prax::core_cpp)

if (PR_DEVELOP)
    # The renderer's passes with lib/render's own set and the wide layout, which the tests that compare the frame
    # renderers draw with (tools/harness/render_fixture.h), and with the default layout storing the core glTF type
    # alone, which draws the unlit type forward.
    pr_render_gbuffer_shaders(render_gbuffer_wide_shaders SET pr_render NAME RenderLibraryWide WIDE)
    pr_render_gbuffer_shaders(render_gbuffer_test_shaders SET pr_render NAME RenderGbufferTest STORES KhronosPbr)
    pr_module_tests(render_gbuffer tests/test_render_gbuffer.cpp tests/test_render_gbuffer_c.c)
    target_link_libraries(render_gbuffer_tests PRIVATE prax::gpu_select prax::render prax::render_forward prax::render_visbuffer
        render_gbuffer_wide_shaders render_gbuffer_test_shaders)
endif()
