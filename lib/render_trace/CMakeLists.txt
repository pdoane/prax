# The ray tracing debug renderer: the passes that draw a frame's views by tracing a ray scene, built on lib/render's
# public headers alone.
pr_library(render_trace INCLUDE include src/render_trace.cpp)
# The shading compiled with lib/render's own set, which a renderer created with no shaders draws with.
_pr_render_trace_passes(pr_render_trace pr_render PRIVATE)
target_link_libraries(pr_render_trace PUBLIC prax::core prax::camera prax::gpu prax::render PRIVATE prax::core_cpp)
# The occlusion calls no material, so it compiles once for every set: for the scene in buffers by handle and through
# slots, and for ray queries.
set(trace_includes ${PROJECT_SOURCE_DIR}/lib/render/include ${PROJECT_SOURCE_DIR}/lib)
pr_slang(pr_render_trace src/render_trace_occlusion.slang VARIABLE kRenderTraceOcclusionShaders INCLUDE ${trace_includes})
pr_slang(pr_render_trace src/render_trace_occlusion.slang VARIABLE kRenderTraceOcclusionSlotShaders
    INCLUDE ${trace_includes} DEFINES PR_RENDER_SLOTS)
pr_slang(pr_render_trace src/render_trace_occlusion.slang VARIABLE kRenderTraceOcclusionRayShaders
    INCLUDE ${trace_includes} DEFINES PR_RENDER_RAYS_HARDWARE)

if (PR_DEVELOP)
    pr_module_tests(render_trace tests/test_render_trace.cpp tests/test_render_trace_c.c)
    target_link_libraries(render_trace_tests PRIVATE prax::gpu_select prax::render)
endif()
