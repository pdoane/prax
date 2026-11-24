# Stages: the presentation of one or a few models: the ground, the light, the exposure and the sphere that frames them.
# It hands each frame's values to the application, and knows no camera, no input and no window.
pr_library(stage INCLUDE include
    src/stage.cpp
)
target_link_libraries(pr_stage PUBLIC prax::core prax::geom prax::gpu prax::model prax::render prax::texture
                               PRIVATE prax::core_cpp)

if (PR_DEVELOP)
    pr_module_tests(stage
        tests/test_stage.cpp
    )
    # The render fixture draws with the three frame renderers (tools/harness/render_fixture.h).
    target_link_libraries(stage_tests PRIVATE prax::gpu_select prax::gltf prax::model prax::render prax::texture prax::render_forward
                                              prax::render_visbuffer prax::render_gbuffer render_gbuffer_wide_shaders)
endif()
