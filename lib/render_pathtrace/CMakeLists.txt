# The path tracer: the pass that draws a frame's views by tracing paths through a ray scene, built on lib/render's
# public headers alone.
pr_library(render_pathtrace INCLUDE include src/render_pathtrace.cpp)
# The pass compiled with lib/render's own set, which a tracer created with no shaders draws with.
_pr_render_pathtrace_passes(pr_render_pathtrace pr_render PRIVATE)
target_link_libraries(pr_render_pathtrace PUBLIC prax::core prax::gpu prax::render PRIVATE prax::core_cpp)

if (PR_DEVELOP)
    pr_module_tests(render_pathtrace tests/test_render_pathtrace.cpp tests/test_render_pathtrace_c.c
        tests/test_render_pathtrace_shadows.cpp)
    target_link_libraries(render_pathtrace_tests PRIVATE prax::gpu prax::gpu_select prax::render prax::render_forward
        prax::render_gbuffer prax::render_visbuffer render_gbuffer_wide_shaders)
    # A shader of the tests' own, which samples and evaluates the scattering of the library's models directly.
    pr_slang(render_pathtrace_tests tests/test_render_pathtrace_scatter.slang VARIABLE kTestPathtraceScatterShaders
        INCLUDE ${PROJECT_SOURCE_DIR}/lib/render/include ${PROJECT_SOURCE_DIR}/lib)
endif()
