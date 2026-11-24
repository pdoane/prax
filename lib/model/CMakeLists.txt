# Models: an asset of a scene format, through a source that describes it in no format's terms, made ready to draw with
# lib/render, with its hierarchy, cameras, lights and animations, and the formats that adapt the scene format libraries,
# one backend for each. The runtime depends on no format, and a program carries only the formats that it creates, and
# so only their format libraries.
pr_library(model INCLUDE include
    src/model.cpp
    src/model_bind.cpp
    src/model_mesh.cpp
    src/model_source.cpp
)
target_link_libraries(pr_model PUBLIC prax::core prax::camera prax::color prax::geom prax::gpu prax::mesh prax::render prax::task
                               prax::texture PRIVATE prax::core_cpp prax::mime)

# The format of glTF assets, over lib/gltf.
pr_backend(model gltf INCLUDE backends/gltf/include SOURCES backends/gltf/src/model_gltf.cpp)
if (PR_MODEL_GLTF)
    target_link_libraries(pr_model PUBLIC prax::gltf)
endif()

# The format of USD layers and packages, over lib/usd and the MaterialX networks that its materials name.
pr_backend(model usd INCLUDE backends/usd/include SOURCES backends/usd/src/model_usd.cpp)
if (PR_MODEL_USD)
    target_link_libraries(pr_model PUBLIC prax::compress prax::usd PRIVATE prax::materialx)
endif()

# The selector: the choice of the backend of each format, and a set of every format.
pr_select(model INCLUDE select/include SOURCES select/src/model_select.cpp LINK prax::compress)

# The shader set of the material types that the formats' sources draw with, and the passes of each frame renderer
# compiled with it, built once for every program that draws models. It is a library of its own, since OpenPBR's shaders
# cost a program that draws no model several megabytes.
pr_library(model_shaders INCLUDE shaders/include
    shaders/src/model_shaders.cpp
)
_pr_render_library_shaders(pr_model_shaders ModelLibrary MATERIAL OpenPbr STRUCT RenderMaterialOpenPbr)
_pr_render_forward_passes(pr_model_shaders pr_model_shaders PRIVATE)
_pr_render_visbuffer_passes(pr_model_shaders pr_model_shaders PRIVATE)
_pr_render_gbuffer_passes(pr_model_shaders pr_model_shaders PRIVATE)
_pr_render_pathtrace_passes(pr_model_shaders pr_model_shaders PRIVATE)
_pr_render_probe_passes(pr_model_shaders pr_model_shaders PRIVATE)
target_link_libraries(pr_model_shaders PUBLIC prax::render prax::render_forward prax::render_visbuffer
                                              prax::render_gbuffer prax::render_pathtrace)

if (PR_DEVELOP)
    pr_module_tests(model
        tests/test_model.cpp
        tests/test_model_c.c
        tests/test_model_mesh.cpp
        tests/test_model_render.cpp
        tests/test_model_usd.cpp
    )
    target_link_libraries(model_tests PRIVATE prax::compress_select prax::image_select prax::gpu_select prax::geom
                                              prax::gltf prax::gpu
                                              prax::image prax::mesh prax::usd prax::render prax::render_forward
                                              prax::render_visbuffer prax::render_gbuffer prax::task prax::texture
                                              prax::texture_select
                                              render_openpbr_test_shaders render_openpbr_test_forward_shaders
                                              render_openpbr_test_visbuffer_shaders render_gbuffer_wide_shaders)
    target_compile_definitions(model_tests PRIVATE PR_GLTF_DIR="${PR_TEST_GLTF_DIR}"
        PR_MATERIALX_DIR="${PR_TEST_MATERIALX_DIR}")
    # The Vulkan backend counts its validation's errors, which the tests check after each case.
    if (PR_GPU_VULKAN)
        target_compile_definitions(model_tests PRIVATE PR_RENDER_TEST_VULKAN)
    endif()
    # On the web, the tests that render run again in a page, on the page's WebGPU.
    if (PR_GPU_WEBGPU)
        pr_page_tests(model tests/test_model_render.cpp)
        target_link_libraries(model_page_tests PRIVATE prax::compress prax::compress_select prax::image_select
                                                       prax::geom prax::gltf prax::gpu prax::gpu_select
                                                       prax::image prax::mesh prax::render prax::render_forward
                                                       prax::render_visbuffer prax::render_gbuffer prax::task
                                                       prax::texture prax::texture_select prax::usd
                                                       render_openpbr_test_shaders render_openpbr_test_forward_shaders
                                                       render_openpbr_test_visbuffer_shaders
                                                       render_gbuffer_wide_shaders)
        target_compile_definitions(model_page_tests PRIVATE PR_RENDER_TEST_WEBGPU)
    endif()
    # The corpus harness, which tools/suite/model.py drives.
    pr_harness(model_corpus prax::model tests/model_corpus.cpp)
    target_link_libraries(model_corpus PRIVATE prax::camera prax::compress_select prax::image_select prax::gpu_select prax::gltf
                                               prax::model_shaders
                                               prax::gpu prax::image
                                               prax::model_select prax::texture prax::texture_select
                                               prax::render prax::render_forward prax::render_visbuffer
                                               prax::render_gbuffer harness_png)
    if (PR_GPU_VULKAN)
        target_compile_definitions(model_corpus PRIVATE PR_RENDER_TEST_VULKAN)
    endif()
endif()
