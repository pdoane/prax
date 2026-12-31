# lib/draw in an SDL application, on a device of the application's own. It links none of lib/gpu's backends.
add_executable(draw_sdl main.cpp gpu_sdl.cpp)
target_include_directories(draw_sdl PRIVATE ${PRAX_ROOT})
target_link_libraries(draw_sdl PRIVATE prax::draw prax::draw_triangles prax::gpu prax::core_cpp SDL3::SDL3)
