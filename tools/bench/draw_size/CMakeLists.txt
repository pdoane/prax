# The draw size clients, which ./dev.sh size draw links in the release build and measures. A release build optimizes
# across libraries at link time, so what a library adds to a program shows only in a linked program. Each client records
# the same drawing and renders it with one executor. draw_size_empty is built and linked as they are and has nothing of
# lib/draw, so the report is what each client adds over it. The build writes the clients that it has to
# draw_size_clients.txt, one "name path" per line, so that an executor that the build leaves out leaves no stale row.
#
# The directory is also a project of its own: a consumer that adds Prax as a subdirectory, configured with the options
# that it passes, and builds the clients that those leave, as ./dev.sh size draw --metal does. It targets the systems
# and optimizes as Prax built on its own does.
cmake_minimum_required(VERSION 3.28)
if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(CMAKE_OSX_ARCHITECTURES arm64 CACHE STRING "The architectures that Apple builds target")
    set(CMAKE_OSX_DEPLOYMENT_TARGET 26.0 CACHE STRING "The oldest macOS or iOS that the build runs on")
    project(draw_size C CXX)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
    set(CMAKE_LINK_LIBRARIES_STRATEGY REORDER_FREELY)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../.. prax EXCLUDE_FROM_ALL)
endif()

add_custom_target(draw_size)
add_executable(draw_size_empty EXCLUDE_FROM_ALL draw_size_empty.cpp)
target_link_libraries(draw_size_empty PRIVATE pr_warnings)
add_dependencies(draw_size draw_size_empty)
set(draw_size_clients "empty $<TARGET_FILE:draw_size_empty>\n")

# Adds the client `name`, built with the definitions `definitions`, a list, and linked with the libraries that follow.
function(draw_size_client name definitions)
    foreach (library ${ARGN})
        if (NOT TARGET ${library})
            return()
        endif()
    endforeach()
    set(target draw_size_${name})
    add_executable(${target} EXCLUDE_FROM_ALL draw_size.cpp)
    target_link_libraries(${target} PRIVATE prax::draw prax::gpu prax::path ${ARGN} pr_warnings)
    target_compile_definitions(${target} PRIVATE ${definitions})
    add_dependencies(draw_size ${target})
    set(draw_size_clients "${draw_size_clients}${name} $<TARGET_FILE:${target}>\n" PARENT_SCOPE)
endfunction()

# The selector's renderer on the platform's GPU device, which runs the GPU executor, the same with color emoji from
# bitmap strikes and without lib/svg, and the CPU executor on a memory device.
if (APPLE)
    set(draw_size_device prax::gpu_metal)
elseif (WIN32)
    set(draw_size_device prax::gpu_d3d12)
else()
    set(draw_size_device prax::gpu_vulkan)
endif()
draw_size_client(gpu PR_DRAW_SIZE_GPU prax::draw_select prax::draw_gpu ${draw_size_device})
draw_size_client(gpu_emoji "PR_DRAW_SIZE_GPU;PR_DRAW_SIZE_EMOJI" prax::draw_select prax::draw_gpu ${draw_size_device}
    prax::draw_glyph_bitmap prax::image_builtin prax::compress_builtin prax::font prax::texture)
draw_size_client(cpu PR_DRAW_SIZE_CPU prax::draw_cpu prax::gpu_memory)
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/draw_size_clients.txt" CONTENT "${draw_size_clients}")
