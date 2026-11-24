# Cameras: what a 3D view sees by, and the controllers that move it. It depends on lib/geom alone, so a renderer, a
# picker and a test share one camera without a GPU.
pr_library(camera INCLUDE include
    src/camera.cpp
    src/camera_orbit.cpp
)
target_link_libraries(pr_camera PUBLIC prax::core prax::geom PRIVATE prax::core_cpp)

if (PR_DEVELOP)
    pr_module_tests(camera
        tests/test_camera.cpp
        tests/test_camera_c.c
    )
endif()
