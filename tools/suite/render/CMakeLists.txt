# The checks of the prax-render suite (tools/suite/prax/render.py): lib/render, its frame renderers and the libraries
# over it, drawn on each GPU device of the system and judged against closed forms, convergence, and what another
# technique, tier or backend draws (tests/render_check.h). They are doctest binaries that the suite's runner drives,
# and no unit test.

# A doctest binary of checks, which links the tests' main() and the checks' fixture.
function(pr_render_checks name)
    add_executable(${name} ${ARGN})
    target_include_directories(${name} PRIVATE ${PROJECT_SOURCE_DIR}/lib ${PROJECT_BINARY_DIR}/slang)
    target_link_libraries(${name} PRIVATE harness test_main prax::core_cpp prax::camera prax::gpu prax::gpu_select
                                          prax::render prax::render_forward prax::render_visbuffer
                                          prax::render_gbuffer prax::texture render_gbuffer_wide_shaders pr_warnings)
    # The Vulkan backend and WebGPU count their validation's errors, which each check's fixture checks.
    if (PR_GPU_VULKAN)
        target_compile_definitions(${name} PRIVATE PR_RENDER_CHECK_VULKAN)
    endif()
    if (PR_GPU_WEBGPU)
        target_compile_definitions(${name} PRIVATE PR_RENDER_CHECK_WEBGPU)
    endif()
endfunction()

set(render_check_includes ${PROJECT_SOURCE_DIR}/lib/render/include ${PROJECT_SOURCE_DIR}/lib)

# lib/render, its frame renderers and the path tracer, with the render tests' shader sets (lib/render/CMakeLists.txt).
pr_render_checks(render_checks
    tests/check_render.cpp
    tests/check_render_area_lights.cpp
    tests/check_render_arrival.cpp
    tests/check_render_clusters.cpp
    tests/check_render_custom.cpp
    tests/check_render_deform.cpp
    tests/check_render_environment.cpp
    tests/check_render_gbuffer.cpp
    tests/check_render_image.cpp
    tests/check_render_layers.cpp
    tests/check_render_openpbr.cpp
    tests/check_render_pathtrace.cpp
    tests/check_render_pathtrace_shadows.cpp
    tests/check_render_probes.cpp
    tests/check_render_rays.cpp
    tests/check_render_source.cpp
    tests/check_render_sun.cpp)
target_link_libraries(render_checks PRIVATE prax::geom prax::render_pathtrace render_test_shaders
                                            render_test_forward_shaders render_test_visbuffer_shaders
                                            render_test_gbuffer_shaders render_gbuffer_test_shaders
                                            render_openpbr_test_shaders render_openpbr_test_forward_shaders
                                            render_openpbr_test_visbuffer_shaders)
# A shader of the checks' own, which includes the library's shading functions as an application's does.
pr_slang(render_checks tests/test_render.slang VARIABLE kTestRenderShaders INCLUDE ${PROJECT_SOURCE_DIR}/lib/render/include)
# The tracer of the checks of ray scenes, for the scene in buffers by handle and through slots, and for ray queries.
pr_slang(render_checks tests/test_render_rays.slang VARIABLE kTestRenderRayHandleShaders INCLUDE ${render_check_includes})
pr_slang(render_checks tests/test_render_rays.slang VARIABLE kTestRenderRaySlotShaders INCLUDE ${render_check_includes}
    DEFINES PR_RENDER_SLOTS)
pr_slang(render_checks tests/test_render_rays.slang VARIABLE kTestRenderRayShaders INCLUDE ${render_check_includes}
    DEFINES PR_RENDER_RAYS_HARDWARE)
# A second, which sums the lobes of the model's layers.
pr_slang(render_checks tests/test_render_layers.slang VARIABLE kTestRenderLayerShaders
    INCLUDE ${PROJECT_SOURCE_DIR}/lib/render/include)
# A shader that samples and evaluates the scattering of the library's models directly.
pr_slang(render_checks tests/test_render_pathtrace_scatter.slang VARIABLE kTestPathtraceScatterShaders
    INCLUDE ${render_check_includes})
# A probe volume's trace compiled with the render tests' set, which the checks of probe volumes update with.
pr_render_probe_shaders(render_check_probe_shaders SET render_test_shaders)
target_link_libraries(render_checks PRIVATE render_check_probe_shaders)

# lib/model and its USD, drawn: glTF assets, skins, morph targets, textures and materials.
pr_render_checks(model_checks tests/check_model_render.cpp tests/check_model_usd.cpp)
target_link_libraries(model_checks PRIVATE prax::compress_select prax::image_select prax::gltf prax::image prax::mesh
                                           prax::model prax::usd prax::task prax::texture_select
                                           render_openpbr_test_shaders render_openpbr_test_forward_shaders
                                           render_openpbr_test_visbuffer_shaders)
target_compile_definitions(model_checks PRIVATE PR_GLTF_DIR="${PR_TEST_GLTF_DIR}"
    PR_MATERIALX_DIR="${PR_TEST_MATERIALX_DIR}")

# The render_features example's pages, by every technique and tier and against the path tracer.
pr_render_checks(features_checks tests/check_render_features.cpp)
target_link_libraries(features_checks PRIVATE render_features_pages render_features_forward_shaders
                                              render_features_visbuffer_shaders render_features_gbuffer_shaders
                                              render_features_trace_shaders prax::render_trace harness_png
                                              render_features_pathtrace_shaders prax::render_pathtrace)
