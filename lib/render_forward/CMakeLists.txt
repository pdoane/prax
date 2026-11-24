# The forward frame renderer: the passes that draw a frame's views of its contents, on every device, built on lib/render's
# public headers alone.
pr_library(render_forward INCLUDE include src/render_forward.cpp)
# The renderer's passes compiled with lib/render's own set, which a renderer created with no shaders draws with.
_pr_render_forward_passes(pr_render_forward pr_render PRIVATE)
target_link_libraries(pr_render_forward PUBLIC prax::core prax::camera prax::gpu prax::render PRIVATE prax::core_cpp)

# Each pass's shaders of the renderer's own are a library of their own, which compiles once for devices with bindless,
# and once for the slots alone.
set(render_forward_shader_includes ${PROJECT_SOURCE_DIR}/lib/render/include ${PROJECT_SOURCE_DIR}/lib)
foreach (pass Background)
    string(TOLOWER ${pass} source)
    pr_slang(pr_render_forward src/render_forward_${source}.slang VARIABLE kRenderForward${pass}Shaders
        INCLUDE ${render_forward_shader_includes})
    pr_slang(pr_render_forward src/render_forward_${source}.slang VARIABLE kRenderForward${pass}SlotShaders
        INCLUDE ${render_forward_shader_includes} DEFINES PR_RENDER_SLOTS)
endforeach()

# The probes' spheres read a volume by handle, so they compile for devices with bindless alone.
pr_slang(pr_render_forward src/render_forward_probes.slang VARIABLE kRenderForwardProbesShaders
    INCLUDE ${render_forward_shader_includes})

if (PR_DEVELOP)
    pr_module_tests(render_forward tests/test_render_forward.cpp tests/test_render_forward_c.c)
    # The forward renderer's passes compiled with lib/render's tests' set, whose slots the tests read.
    target_link_libraries(render_forward_tests PRIVATE prax::gpu prax::gpu_select prax::render prax::render_visbuffer
        prax::render_gbuffer render_gbuffer_wide_shaders render_test_forward_shaders)
endif()
