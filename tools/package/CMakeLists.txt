# A program that consumes Prax as an application does, which ./dev.sh package builds and runs: from the installed
# package, or from the source tree through FetchContent when PRAX_SOURCE_DIR names it.
cmake_minimum_required(VERSION 3.28)
project(prax_consumer C CXX)
# What README.md says a consumer sets, so that the linker does not warn about a static library that the link line
# repeats.
set(CMAKE_LINK_LIBRARIES_STRATEGY REORDER_FREELY)

set(PRAX_SOURCE_DIR "" CACHE PATH "Prax's source tree, which FetchContent adds in place of the installed package")
if (PRAX_SOURCE_DIR)
    include(FetchContent)
    FetchContent_Declare(prax SOURCE_DIR ${PRAX_SOURCE_DIR})
    FetchContent_MakeAvailable(prax)
else()
    find_package(prax 0.1 REQUIRED COMPONENTS draw text font html_quickjs render render_forward
        render_gbuffer)
endif()

add_executable(consumer consumer.cpp)
target_link_libraries(consumer PRIVATE prax::draw prax::text prax::font prax::html_quickjs prax::render
    prax::render_forward prax::render_gbuffer)
# A shader set with a material type of the consumer's own, of an attribute of the vertices that only it knows, which
# compiles lib/render's passes with the consumer's Slang source as an application's build does. The set is a library,
# which the consumer links.
pr_render_shaders(consumer_shaders Consumer
    SOURCES consumer/consumer_materials.slang
    MATERIAL Stripes STRUCT ConsumerStripes)
# The forward renderer's passes compiled with the set, as an application that draws with the set compiles them.
pr_render_forward_shaders(consumer_forward_shaders SET consumer_shaders)
# The deferred renderer's passes with its default layout, which stores the consumer's type beside the core glTF type.
pr_render_gbuffer_shaders(consumer_gbuffer_shaders SET consumer_shaders STORES KhronosPbr Stripes)
target_link_libraries(consumer PRIVATE consumer_shaders consumer_forward_shaders consumer_gbuffer_shaders)
# A build with a GPU backend compiles shaders for it, and the consumer checks that its set holds them.
get_property(shader_targets GLOBAL PROPERTY PR_SHADER_TARGETS)
if (shader_targets)
    target_compile_definitions(consumer PRIVATE CONSUMER_HAS_SHADER_TARGETS)
endif()
