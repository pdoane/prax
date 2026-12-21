# Competitive analysis: Prax beside other implementations of what it does, in speed and in what each produces
# (compare/README.md). It is a project of its own, which consumes Prax as an application does, from the installed
# package, so that Prax's build never fetches or compiles another implementation. ./dev.sh compare installs Prax, and
# configures, builds and runs this project.
cmake_minimum_required(VERSION 3.28)
project(prax_compare C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# What README.md says a consumer sets, so that the linker does not warn about a static library that the link line
# repeats.
set(CMAKE_LINK_LIBRARIES_STRATEGY REORDER_FREELY)
# Every program is at the top of the build, where ./dev.sh compare runs it.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})

find_package(prax 0.1 REQUIRED COMPONENTS core core_cpp compress compress_select zstd layout font text text_select
                                          vterm wasm exr image image_select image_builtin av1 heif markdown intl
                                          date_time locale unicode storage file file_select path clock
                                          clock_select draw draw_cpu gpu gpu_memory gpu_select texture svg app
                                          resource resource_select color font_select font_bundle css html html_js dom
                                          dom_js fetch fetch_select http http_select net net_select net_null tls
                                          tls_select task task_select json url audio audio_memory media semantic
                                          draw_writer_select
                             OPTIONAL_COMPONENTS draw_gpu)

# Prax's source tree, for the measuring code that the comparisons share with Prax's own benchmarks (tools/harness).
get_filename_component(PRAX_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/.. ABSOLUTE)

include(cmake/dependencies.cmake)

# A library of another implementation, built from its sources: its warnings are its own, and its headers are a
# system's, so that the comparisons' warnings stay on their own code.
function(compare_third_party)
    foreach (target IN LISTS ARGN)
        set_target_properties(${target} PROPERTIES SYSTEM ON)
        target_compile_options(${target} PRIVATE $<IF:$<CXX_COMPILER_ID:MSVC>,/W0,-w>)
    endforeach()
endfunction()

# The warnings of the comparisons' own code.
add_library(compare_warnings INTERFACE)
target_compile_options(compare_warnings INTERFACE
    $<IF:$<CXX_COMPILER_ID:MSVC>,/W4 /WX,-Wall -Wextra -Werror -Wno-unused-parameter -Wno-missing-field-initializers>)

# The measuring code of Prax's benchmarks (tools/harness/harness.h), which reads the processor's counters.
add_library(compare_harness STATIC ${PRAX_ROOT}/tools/harness/harness.cpp ${PRAX_ROOT}/tools/harness/harness_clock.cpp
                                   ${PRAX_ROOT}/tools/harness/cpu_counters.cpp)
target_include_directories(compare_harness PUBLIC ${PRAX_ROOT})
target_link_libraries(compare_harness PUBLIC prax::clock prax::core prax::core_cpp PRIVATE prax::clock_select)

# The codecs and the PNG files of the harnesses (tools/harness/harness_codecs.h, harness_png.h).
add_library(compare_png STATIC ${PRAX_ROOT}/tools/harness/harness_codecs.cpp ${PRAX_ROOT}/tools/harness/harness_png.cpp)
target_include_directories(compare_png PUBLIC ${PRAX_ROOT})
target_link_libraries(compare_png PUBLIC prax::compress prax::image prax::compress_select prax::image_select
                                         prax::core)

# The system's file system of the harnesses (tools/harness/harness_files.h).
add_library(compare_files STATIC ${PRAX_ROOT}/tools/harness/harness_files.cpp)
target_include_directories(compare_files PUBLIC ${PRAX_ROOT})
target_link_libraries(compare_files PUBLIC prax::file PRIVATE prax::file_select)

# A program of one domain's comparisons, linked with the harness and the warnings.
function(compare_program name)
    add_executable(${name} ${ARGN})
    target_link_libraries(${name} PRIVATE compare_harness compare_warnings)
endfunction()

add_subdirectory(compress)
add_subdirectory(flex)
add_subdirectory(vterm)

# lib/core's number conversions and format strings beside the C++ standard library's.
compare_program(number_compare numbers/number_compare.cpp)
target_link_libraries(number_compare PRIVATE prax::core_cpp)
compare_program(format_compare format/format_compare.cpp)
target_link_libraries(format_compare PRIVATE prax::core_cpp)

add_subdirectory(wasm)
add_subdirectory(exr)
add_subdirectory(av1)
add_subdirectory(lottie)
add_subdirectory(markdown)
add_subdirectory(font)
add_subdirectory(draw)
# The storage comparison starts writers in other processes with posix_spawn.
if (NOT WIN32)
    add_subdirectory(storage)
endif()
if (APPLE)
    add_subdirectory(intl)
    add_subdirectory(terminals)
endif()

# The resources of the programs that read them, such as the fonts of the drawings that compare/draw renders.
pr_stage_resources()
