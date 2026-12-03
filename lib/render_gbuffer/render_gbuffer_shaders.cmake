# The deferred renderer's passes compiled with a shader set and a layout of the G-buffer (pr/render_gbuffer.h).
#
#   pr_render_gbuffer_shaders(<target> SET <set target> [NAME <Name>] [EXCLUDE_FROM_ALL]
#       [WIDE | LAYOUT <structure> TARGETS <format>...] [SOURCES <file>...] [STORES <Type>...])
#
# compiles the deferred renderer's passes that call a set's materials, the masked depth of the shadow, the G-buffer's
# surfaces, the lighting and the surfaces that are drawn over it, for a device with bindless, with the set of
# <set target> (pr_render_shaders, render_shaders.cmake) and one layout of the G-buffer, and adds the static library
# <target>, which holds them. Its sources include "render_gbuffer_shaders/<Name>GbufferShaders.h", which declares
# <name>GbufferShaders, the function that returns them, which a deferred renderer of a renderer of that set is created
# with (prRenderGbufferCreate). <Name> is the set's name unless NAME gives it, as it must for a second layout of one set.
# The library links prax::render_gbuffer and the set.
#
# A layout is LAYOUT, the Slang structure whose fields are the targets, in the Slang SOURCES, which implement the
# contract of pr/render_gbuffer.slang; TARGETS, the format of each target, in the order of the structure's fields, each
# the name of a PrGpuFormat without its prefix (Rgba8, Rgba16F, ...); and STORES, the material types of the set whose
# surfaces it holds. Without LAYOUT, the layout is the renderer's default, which holds the Khronos PBR model without its
# layers in 24 bytes a pixel (render_gbuffer_compact.slang), or with WIDE the renderer's wide one, which holds it in
# 32-bit floats (render_gbuffer_wide.slang), and SOURCES follow the layout's own: such a source stores a model of the
# set's own in the layout's structure. Each stores the types KhronosPbr and Unlit unless STORES names others. The
# renderer draws every type that the layout does not store forward, over the lit color.
#
# The file serves the source tree and the installed package. A renderer's pass sources are in its module's src in the
# source tree, and in the package's shaders (PR_RENDER_SHADER_PASSES, render_shaders.cmake), beside the contract's
# include directory.

# Adds the deferred renderer's passes for the set of `set` and a layout to `target`, and the source of the function that
# returns them, whose header the targets that link `target` see if `scope` is PUBLIC. The arguments after `scope` are
# pr_render_gbuffer_shaders' NAME, WIDE, LAYOUT, SOURCES, TARGETS and STORES.
function(_pr_render_gbuffer_passes target set scope)
    cmake_parse_arguments(PARSE_ARGV 3 GBUFFER "WIDE" "NAME;LAYOUT" "SOURCES;TARGETS;STORES")
    set(where "pr_render_gbuffer_shaders(${target})")
    if (GBUFFER_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "${where}: unknown arguments ${GBUFFER_UNPARSED_ARGUMENTS}")
    endif()
    get_target_property(set_name ${set} PR_RENDER_SET_NAME)
    if (NOT set_name)
        message(FATAL_ERROR "${where}: ${set} holds no shader set (pr_render_shaders)")
    endif()
    set(name ${set_name})
    if (GBUFFER_NAME)
        set(name ${GBUFFER_NAME})
    endif()
    get_property(passes GLOBAL PROPERTY PR_RENDER_SHADER_PASSES)
    set(sources ${passes}/render_gbuffer/src)

    set(layout_sources "")
    if (GBUFFER_LAYOUT)
        if (GBUFFER_WIDE OR NOT GBUFFER_SOURCES OR NOT GBUFFER_TARGETS OR NOT GBUFFER_STORES)
            message(FATAL_ERROR "${where}: a layout is LAYOUT <structure> TARGETS <format>... SOURCES <file>... \
STORES <Type>..., without WIDE")
        endif()
        set(layout ${GBUFFER_LAYOUT})
        set(formats ${GBUFFER_TARGETS})
    elseif (GBUFFER_TARGETS)
        message(FATAL_ERROR "${where}: TARGETS describe a LAYOUT")
    elseif (GBUFFER_WIDE)
        set(layout GbufferWide)
        set(layout_sources ${sources}/render_gbuffer_wide.slang)
        set(formats Rgba32F Rgba32F Rgba32F Rgba32F)
    else()
        set(layout GbufferCompact)
        set(layout_sources ${sources}/render_gbuffer_compact.slang)
        set(formats Rgba8Srgb Rg16 Rg16 Rgba8 Rgba16F)
    endif()
    foreach (file IN LISTS GBUFFER_SOURCES)
        cmake_path(ABSOLUTE_PATH file NORMALIZE)
        list(APPEND layout_sources ${file})
    endforeach()
    set(stores KhronosPbr Unlit)
    if (GBUFFER_STORES)
        set(stores ${GBUFFER_STORES})
    endif()
    list(LENGTH formats target_count)
    if (target_count GREATER 8)
        message(FATAL_ERROR "${where}: a layout has at most 8 targets (kPrRenderGbufferMaxTargets)")
    endif()
    set(format_list "")
    foreach (format IN LISTS formats)
        if (NOT format MATCHES "^[A-Za-z0-9]+$")
            message(FATAL_ERROR "${where}: ${format} is no name of a PrGpuFormat")
        endif()
        string(APPEND format_list "PrGpuFormat_${format}, ")
    endforeach()
    string(REGEX REPLACE ", $" "" format_list "${format_list}")

    # The layout's structure is RenderGbufferLayout, for the contract and the passes.
    set(directory ${CMAKE_CURRENT_BINARY_DIR}/render_gbuffer_shaders/${name})
    file(CONFIGURE OUTPUT ${directory}/${name}GbufferLayout.slang CONTENT
"// Generated by pr_render_gbuffer_shaders (render_gbuffer_shaders.cmake) for the layout ${name}. Do not edit.

typedef ${layout} RenderGbufferLayout;
" @ONLY)
    set(include ${passes}/render_gbuffer/include)
    set(layout_head ${directory}/${name}GbufferLayout.slang ${layout_sources})
    pr_render_pass_shaders(${target} ${name}GbufferDepthMask SET ${set} SOURCE ${sources}/render_gbuffer_depth_mask.slang
        VERTEX_PER_GEOMETRY depthMaskVertex
        FRAGMENT_PER_GEOMETRY depthMaskPixel depthMaskPixelOf)
    pr_render_pass_shaders(${target} ${name}GbufferGeometry SET ${set} INCLUDE ${include}
        SOURCE ${layout_head} ${sources}/render_gbuffer_geometry.slang
        VERTEX_PER_GEOMETRY geometryVertex
        FRAGMENT_PER_SHADER geometryPixel geometryPixelOf RETURNS RenderGbufferLayout MATERIALS ${stores})
    pr_render_pass_shaders(${target} ${name}GbufferLight SET ${set} INCLUDE ${include}
        SOURCE ${layout_head} ${sources}/render_gbuffer_light.slang
        MODEL_DISPATCH lightModel lightOf RETURNS float4 PARAMETERS RenderGbufferLayout RenderSurfaceInputs int2
        MATERIALS ${stores}
        MODEL_DISPATCH lightPunctualModel lightPunctualOf RETURNS float4
            PARAMETERS RenderGbufferLayout RenderSurfaceInputs int2
        MATERIALS ${stores})
    pr_render_pass_shaders(${target} ${name}GbufferSurfaces SET ${set} SOURCE ${sources}/render_gbuffer_surfaces.slang
        VERTEX_PER_GEOMETRY surfaceVertex
        FRAGMENT_PER_SHADER surfacePixel surfacePixelOf
        FRAGMENT_PER_SHADER surfacePunctualPixel surfacePunctualPixelOf)

    string(SUBSTRING ${name} 0 1 first)
    string(SUBSTRING ${name} 1 -1 rest)
    string(TOLOWER ${first} first)
    string(SUBSTRING ${set_name} 0 1 set_first)
    string(SUBSTRING ${set_name} 1 -1 set_rest)
    string(TOLOWER ${set_first} set_first)
    file(CONFIGURE OUTPUT ${directory}/include/render_gbuffer_shaders/${name}GbufferShaders.h CONTENT
"// Generated by pr_render_gbuffer_shaders (render_gbuffer_shaders.cmake) for the layout ${name} of the shader set
// ${set_name}. Do not edit.

#pragma once

#include \"pr/render_gbuffer.h\"

#if defined(__cplusplus)
extern \"C\" {
#endif

// Returns the deferred renderer's passes compiled with the set and the layout, which a deferred renderer is created
// with (prRenderGbufferCreate).
const PrRenderGbufferShaders* PR_NONNULL ${first}${rest}GbufferShaders(void);

#if defined(__cplusplus)
}
#endif
" @ONLY)
    file(CONFIGURE OUTPUT ${directory}/${name}GbufferShaders.cpp CONTENT
"// Generated by pr_render_gbuffer_shaders (render_gbuffer_shaders.cmake) for the layout ${name} of the shader set
// ${set_name}. Do not edit.

#include \"render_gbuffer_shaders/${name}GbufferShaders.h\"

#include \"render_shaders/${set_name}Shaders.h\"

#include \"${name}GbufferDepthMaskPass.h\"
#include \"${name}GbufferGeometryPass.h\"
#include \"${name}GbufferLightPass.h\"
#include \"${name}GbufferSurfacesPass.h\"

const PrRenderGbufferShaders* ${first}${rest}GbufferShaders(void) {
    static const PrGpuFormat formats[] = {${format_list}};
    static const PrRenderGbufferShaders shaders = {
        ${set_first}${set_rest}ShaderSet(),
        {k${name}GbufferDepthMaskHandleShaders, sizeof(k${name}GbufferDepthMaskHandleShaders)},
        {k${name}GbufferGeometryHandleShaders, sizeof(k${name}GbufferGeometryHandleShaders)},
        {k${name}GbufferLightHandleShaders, sizeof(k${name}GbufferLightHandleShaders)},
        {k${name}GbufferSurfacesHandleShaders, sizeof(k${name}GbufferSurfacesHandleShaders)},
        kDepthMaskVertex,
        kDepthMaskPixel,
        kGeometryVertex,
        kGeometryPixel,
        kSurfaceVertex,
        {kSurfacePixel, kSurfacePunctualPixel},
        ${target_count},
        formats,
    };
    return &shaders;
}
" @ONLY)
    get_target_property(set_directory ${set} PR_RENDER_SET_DIRECTORY)
    target_sources(${target} PRIVATE ${directory}/${name}GbufferShaders.cpp)
    target_include_directories(${target} ${scope} $<BUILD_INTERFACE:${directory}/include>
        PRIVATE ${set_directory}/include)
endfunction()

function(pr_render_gbuffer_shaders target)
    cmake_parse_arguments(PARSE_ARGV 1 GBUFFER "EXCLUDE_FROM_ALL" "SET" "")
    if (NOT GBUFFER_SET)
        message(FATAL_ERROR "pr_render_gbuffer_shaders(${target}): the arguments start with SET <set target>")
    endif()
    set(exclude "")
    if (GBUFFER_EXCLUDE_FROM_ALL)
        set(exclude EXCLUDE_FROM_ALL)
    endif()
    add_library(${target} STATIC ${exclude})
    _pr_render_gbuffer_passes(${target} ${GBUFFER_SET} PUBLIC ${GBUFFER_UNPARSED_ARGUMENTS})
    target_link_libraries(${target} PUBLIC prax::render_gbuffer ${GBUFFER_SET})
    if (TARGET pr_warnings)
        target_link_libraries(${target} PRIVATE pr_warnings)
    endif()
endfunction()
