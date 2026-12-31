# Applications of other toolkits that embed Prax (embed/README.md). It is a project of its own, which takes Prax's
# source as an application does, through FetchContent and with Prax's default options, so that Prax's build never needs
# Swift, Qt or SDL. ./dev.sh embed configures, builds and runs it.
cmake_minimum_required(VERSION 3.28)

# Swift compiles for the system that CMAKE_Swift_COMPILER_TARGET names, which it is told before it is enabled. The
# oldest systems are Prax's own (README.md).
set(EMBED_LANGUAGES C CXX)
if (CMAKE_SYSTEM_NAME MATCHES "^(iOS|tvOS|visionOS)$" OR (NOT CMAKE_SYSTEM_NAME AND CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin"))
    list(APPEND EMBED_LANGUAGES Swift)
    if (CMAKE_SYSTEM_NAME STREQUAL "visionOS")
        set(oldest 2.0)
        set(swift_system xros)
    elseif (CMAKE_SYSTEM_NAME)
        set(oldest 17.0)
        string(TOLOWER ${CMAKE_SYSTEM_NAME} swift_system)
    else()
        set(oldest 14.0)
        set(swift_system macosx)
    endif()
    set(CMAKE_OSX_DEPLOYMENT_TARGET ${oldest} CACHE STRING "The oldest system that the build runs on")
    set(CMAKE_Swift_COMPILER_TARGET arm64-apple-${swift_system}${CMAKE_OSX_DEPLOYMENT_TARGET})
    if (CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
        string(APPEND CMAKE_Swift_COMPILER_TARGET -simulator)
    endif()
endif()
project(prax_embed ${EMBED_LANGUAGES})
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# What README.md says a consumer sets, so that the linker does not warn about a static library that the link line
# repeats.
set(CMAKE_LINK_LIBRARIES_STRATEGY REORDER_FREELY)
# Every program is at the top of the build, where ./dev.sh embed runs it.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
if (ANDROID)
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
endif()

include(FetchContent)
get_filename_component(PRAX_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/.. ABSOLUTE)
FetchContent_Declare(prax SOURCE_DIR ${PRAX_ROOT} EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(prax)

# The view that the hosts share. It names lib/app for the types of its events, and links none of lib/app's backends.
add_library(embed_view STATIC embed_view.cpp)
target_include_directories(embed_view PUBLIC ${PRAX_ROOT})
target_link_libraries(embed_view PUBLIC prax::app prax::surface prax::geom
                                 PRIVATE prax::clock prax::clock_select prax::draw prax::draw_select prax::file
                                         prax::file_select prax::font prax::font_select prax::gpu prax::gpu_select
                                         prax::layout prax::task prax::task_select prax::text prax::text_select
                                         prax::ui prax::ui_cpp prax::core_cpp)

if (APPLE)
    add_subdirectory(swiftui)
endif()
if (EMSCRIPTEN)
    add_subdirectory(web)
endif()
if (ANDROID)
    add_subdirectory(android)
endif()

# The desktop's toolkits, each where the system has it.
if (NOT CMAKE_CROSSCOMPILING)
    find_package(Qt6 COMPONENTS Widgets)
    if (Qt6_FOUND)
        add_subdirectory(qt)
    endif()
    find_package(SDL3 3.4)
    if (SDL3_FOUND)
        add_subdirectory(sdl)
    endif()
endif()

# The resources of the libraries that the hosts link, and on Android the Java sources (cmake/resources.cmake).
pr_stage_resources()
