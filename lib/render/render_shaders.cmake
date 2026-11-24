# The shader sets of lib/render (pr/render_shaders.h): the material types and the shading models that a renderer draws
# with, and the passes of a frame renderer compiled with a set.
#
#   pr_render_shaders(<target> <Name> [EXCLUDE_FROM_ALL]
#       [SOURCES <file>...] [INCLUDE <directory>...] [DEFINES <macro>...] [PRECISE_MATH]
#       [TABLE <Table> EXTENT <width> <height>]...
#       [MATERIAL <Type> STRUCT <structure>]...
#       [GEOMETRY <Kind> STRUCT <structure> [TRIANGLES]]...)
#
# makes the Slang SOURCES the shader set <Name>, and adds the static library <target>, which is the set. A target that
# creates a renderer with the set links <target>, and so do the targets that name the set's material types, such as a
# library of an application's scenes and its tests:
#
#   target_link_libraries(my_app PRIVATE my_shaders)
#
# Their sources include "render_shaders/<Name>Shaders.h", which declares the function <name>ShaderSet that returns the
# set, the id k<Name>Material<Type> of each material type, the index k<Name><Type>Texture<Field> of each texture and
# k<Name><Type>Attribute<Field> of each attribute that a type declares, the id k<Name>Table<Table> of each table, and the
# index k<Name>Geometry<Kind> of each kind of geometry. <Name>, <Type>, <Table> and <Kind> are identifiers that begin
# with a capital. The library links prax::render, and carries it
# to the targets that link the set. EXCLUDE_FROM_ALL builds the library only for a target that links it.
#
# MATERIAL adds a material type. STRUCT names the structure of the SOURCES that implements IRenderMaterial
# (pr/render_surface.slang), which declares everything that the type reads: its parameter record, its textures with
# their stand-ins, and the attributes of a mesh's vertices, and names its shading model. Nothing about a type is
# written here but its name. A shading model is not declared here either: it is the structure that a material type
# names as its Surface. The library's OpenPBR type is a type like any other: a set that wants it adds MATERIAL OpenPbr
# STRUCT RenderMaterialOpenPbr, since every set's sources include the library's types.
#
# GEOMETRY adds a kind of geometry: the structure of the SOURCES that implements IRenderGeometry
# (pr/render_geometry.slang), whose draws a content of the kind issues (pr/render_content.h), and which every frame
# renderer's passes are compiled for, with every material type of the set. TRIANGLES states that the structure also
# implements IRenderGeometryTriangles, which a renderer that shades a pixel from the triangle that it shows needs; a
# renderer of that kind does not draw a geometry without it. Every set begins with lib/render's mesh geometry, the kind
# Mesh, which has triangles on a device with bindless (pr/render_mesh.slang).
#
# TABLE adds a lookup table of <width> by <height> texels, which the set's sources sample as kRenderTable<Table>
# (pr/render_table.slang). The set's header names the table's id, k<Name>Table<Table>, by which the application gives
# the function that writes the table's texels when it creates a renderer (PrRenderOptions::tables). A renderer keeps
# every table of its set in one texture, one under another, so the sum of their heights is at most the height of the
# device's largest texture. A table of the library's own names its function here, with FILL.
#
# Every set begins with the library's own table and its four types, Gltf, Unlit, GltfLayered and UsdPreview
# (PR_RENDER_STANDARD_SHADERS), which this function reads as it reads an application's, and which a renderer finds by
# their names. The library's headers define the constant of its table, which is therefore the set's first.
# INCLUDE names directories that the sources include from, beside pr/. DEFINES names macros that the sources compile
# with, each defined to 1. PRECISE_MATH compiles the set's arithmetic as it is written, without the fusing and
# reassociation of fast math, which costs some speed and makes the binding tiers draw the same bits
# (shader_library.cmake).
#
# The set compiles no shaders of its own. A frame renderer compiles each of its passes with the set
# (pr_render_pass_shaders, below), and the renderer's library offers a function that does it for its passes.
#
# The build reads the set (render_shaders_check.cmake): it fails with what is wrong, and writes the set's data, its
# header, and the set's Slang, which a pass includes, from what the compiler reflects of each type.
#
#   pr_render_pass_shaders(<target> <Name> SET <set target> SOURCE <file>... [SLOTS <header>] [RAYS]
#       [INCLUDE <directory>...]
#       [VERTEX_PER_GEOMETRY <prefix>]...
#       [FRAGMENT_PER_GEOMETRY <prefix> <function> [RETURNS <type> [<semantic>]]]...
#       [FRAGMENT_PER_SHADER <prefix> <function> [RETURNS <type> [<semantic>]] [MATERIALS <Type>...]]...
#       [VERTEX_PER_TRIANGLES <prefix>]...
#       [FRAGMENT_PER_TRIANGLES <prefix> <function> [RETURNS <type> [<semantic>]]]...
#       [FRAGMENT_PER_SHADER_TRIANGLES <prefix> <function> [RETURNS <type> [<semantic>]]]...
#       [MODEL_DISPATCH <name> <function> RETURNS <type> [PARAMETERS <type>...] [MATERIALS <Type>...]]...
#       [TRIANGLES_DISPATCH <name> <function> RETURNS <type> [PARAMETERS <type>...]]...)
#
# compiles a frame renderer's pass, the Slang SOURCE files, with the set of <set target> into the shader library <Name>,
# for a device with bindless and, with SLOTS, for the slots alone, and adds what it generates to <target>'s sources.
# SLOTS names the header that the pass's C and Slang share, which numbers the pass's slots (pr/render_scene.slang). With
# RAYS, a pass that traces rays (pr/render_rays.slang) compiles a third library, for a device with bindless and ray
# queries, with PR_RENDER_RAYS_HARDWARE defined; the other two trace the scene in buffers. A source of <target> includes
# "<Name>Pass.h", which defines k<Name>HandleShaders, with SLOTS k<Name>SlotShaders and with RAYS k<Name>RayShaders, the
# libraries' bytes, and for each group below k<Prefix>, its entry points' names by geometry, by shader or by kind of
# geometry of the set (PrRenderShaderSet), with k<Prefix>Count.
#
# The pass's source is generated: it includes the SLOTS header, the set's Slang ("render_shader_set.slang", which
# includes the set's sources and pr/render_mesh.slang), then each SOURCE in order, and then the entry points of each
# group, which call
# the generic functions that the sources define. Each group but a dispatch adds an entry point for each geometry, each
# shader or each kind of the set, named <prefix> and its index, whose name is empty where the group has none:
#
#   VERTEX_PER_GEOMETRY: the geometry's vertex shader (IRenderGeometry::vertex, pr/render_geometry.slang).
#   FRAGMENT_PER_GEOMETRY: a fragment shader that takes the geometry's varyings and returns function(inputs, point),
#       the point of the surface and the geometry's point there (IRenderPoint), as a value of <type> with <semantic>,
#       or nothing by default.
#   FRAGMENT_PER_SHADER: a fragment shader that takes the varyings of the shader's geometry and returns
#       function<M>(inputs, attributes, textures) for the shader's material type M (IRenderMaterial), whose attributes
#       the geometry fills, as float4 with SV_Target by default. With MATERIALS, only the shaders of the material types
#       named have one.
#   VERTEX_PER_TRIANGLES: for a kind of geometry with triangles, a vertex shader of a draw that is not indexed, which
#       returns the kind's triangle varyings (IRenderTriangles::vertex).
#   FRAGMENT_PER_TRIANGLES: for a kind with triangles, a fragment shader that takes those varyings and returns
#       function<T>(varyings) for the kind's triangles T (IRenderTriangles), as float4 with SV_Target by default.
#   FRAGMENT_PER_SHADER_TRIANGLES: for a shader of a kind with triangles, a fragment shader that takes the pixel's
#       position and returns function<T>(position) for the kind's triangles T whose materials are of the shader's
#       material type (IRenderTriangles), as float4 with SV_Target by default, for a device with bindless.
#   MODEL_DISPATCH: a function <name>(uint model, <parameters>...) that returns function<S>(<parameters>...) for the
#       shading model S of index `model` (renderVariantModel), among the models of the material types that MATERIALS
#       names, or of every type of the set, with the first of them for any other index.
#   TRIANGLES_DISPATCH: a function <name>(uint kind, <parameters>...) that returns function<T>(<parameters>...) for the
#       triangles T of the kind of geometry `kind`, among the kinds with triangles, for a device with bindless.
#
# The source defines the frame functions that the library's ambient functions read (pr/render_frame.slang).
#
# The file serves the source tree and the installed package. Each sets the global properties PR_SHADER_TARGETS and
# PR_SHADER_METAL_SDK, which name the shader libraries' targets (shader_library.cmake), and includes slang.cmake, whose
# pr_slangc gives the compiler.

# Where the scripts, the headers that the shaders include, and the frame renderers' pass sources are. In the installed
# package the scripts are beside this file, and the package's configuration names the other two. In the source tree each
# is in its module, and a renderer's pass sources are in lib/<renderer>/src.
if (EXISTS ${CMAKE_CURRENT_LIST_DIR}/shader_library.cmake)
    set_property(GLOBAL PROPERTY PR_RENDER_SHADER_SCRIPTS ${CMAKE_CURRENT_LIST_DIR})
else()
    cmake_path(SET _pr_render_root NORMALIZE ${CMAKE_CURRENT_LIST_DIR}/../..)
    set_property(GLOBAL PROPERTY PR_RENDER_SHADER_SCRIPTS ${_pr_render_root}/cmake)
    set_property(GLOBAL PROPERTY PR_RENDER_SHADER_INCLUDES ${_pr_render_root}/lib/gpu/include
        ${_pr_render_root}/lib/render/include)
    set_property(GLOBAL PROPERTY PR_RENDER_SHADER_PASSES ${_pr_render_root}/lib)
endif()
set_property(GLOBAL PROPERTY PR_RENDER_SHADER_CHECK ${CMAKE_CURRENT_LIST_DIR}/render_shaders_check.cmake)
set_property(GLOBAL PROPERTY PR_RENDER_PASS_GENERATOR ${CMAKE_CURRENT_LIST_DIR}/render_pass_shaders.cmake)

# The library's tables and its material types, in pr_render_shaders' own arguments.
set_property(GLOBAL PROPERTY PR_RENDER_STANDARD_SHADERS
    TABLE SplitSum EXTENT 32 32 FILL prRenderSplitSumTable
    TABLE LtcMatrix EXTENT 64 64 FILL prRenderLtcMatrixTable
    TABLE LtcAmplitude EXTENT 64 64 FILL prRenderLtcAmplitudeTable
    MATERIAL KhronosPbr STRUCT RenderMaterialKhronosPbr
    MATERIAL Unlit STRUCT RenderMaterialUnlit
    MATERIAL KhronosPbrLayered STRUCT RenderMaterialKhronosPbrLayered
    MATERIAL UsdPreview STRUCT RenderMaterialUsdPreview)

# Generates the files of the shader set `name` from pr_render_shaders' arguments, and the rule that checks it. Sets, in
# the caller's scope, _pr_render_set_sources to the sources of the target that holds the set, and
# _pr_render_set_directory to the directory of the set's files, whose `include` holds the set's header. Records on
# `target`, which holds the set, what pr_render_pass_shaders compiles a pass with.
function(_pr_render_shader_set target name)
    set(where "pr_render_shaders(${target} ${name})")
    if (NOT name MATCHES "^[A-Z][A-Za-z0-9]*$")
        message(FATAL_ERROR "${where}: the set's name is an identifier that begins with a capital")
    endif()
    get_property(scripts GLOBAL PROPERTY PR_RENDER_SHADER_SCRIPTS)
    get_property(includes GLOBAL PROPERTY PR_RENDER_SHADER_INCLUDES)
    get_property(passes GLOBAL PROPERTY PR_RENDER_SHADER_PASSES)
    get_property(check GLOBAL PROPERTY PR_RENDER_SHADER_CHECK)
    get_property(standard GLOBAL PROPERTY PR_RENDER_STANDARD_SHADERS)
    pr_slangc(slangc)

    # The arguments before the first table or type are the set's own. The rest are groups, one for each table and one
    # for each type, after the library's.
    set(head "")
    set(groups ${standard})
    set(in_head TRUE)
    foreach (argument IN LISTS ARGN)
        if (argument MATCHES "^(MATERIAL|TABLE|GEOMETRY)$")
            set(in_head FALSE)
        endif()
        if (in_head)
            list(APPEND head "${argument}")
        else()
            list(APPEND groups "${argument}")
        endif()
    endforeach()
    set(group_count 0)
    set(table_count 0)
    set(geometry_count 0)
    foreach (argument IN LISTS groups)
        if (argument STREQUAL "MATERIAL")
            math(EXPR group_count "${group_count} + 1")
            set(group_${group_count} "")
            set(into group_${group_count})
        elseif (argument STREQUAL "GEOMETRY")
            math(EXPR geometry_count "${geometry_count} + 1")
            set(geometry_${geometry_count} "")
            set(into geometry_${geometry_count})
        elseif (argument STREQUAL "TABLE")
            math(EXPR table_count "${table_count} + 1")
            set(table_${table_count} "")
            set(into table_${table_count})
        endif()
        list(APPEND ${into} "${argument}")
    endforeach()
    cmake_parse_arguments(SET "PRECISE_MATH" "" "SOURCES;INCLUDE;DEFINES" ${head})
    if (SET_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "${where}: unknown arguments: ${SET_UNPARSED_ARGUMENTS}")
    endif()
    set(sources "")
    foreach (source IN LISTS SET_SOURCES)
        cmake_path(ABSOLUTE_PATH source NORMALIZE)
        if (NOT EXISTS "${source}")
            message(FATAL_ERROR "${where}: no source at ${source}")
        endif()
        list(APPEND sources "${source}")
    endforeach()
    set(user_includes "")
    foreach (include IN LISTS SET_INCLUDE)
        cmake_path(ABSOLUTE_PATH include NORMALIZE)
        list(APPEND user_includes "${include}")
    endforeach()

    # The tables, one under another in the texture that holds them. The library's headers define the constants of the
    # library's tables, which are the first, and the set's sources get a constant for each of the others.
    list(LENGTH standard standard_length)
    set(standard_tables 0)
    foreach (argument IN LISTS standard)
        if (argument STREQUAL "TABLE")
            math(EXPR standard_tables "${standard_tables} + 1")
        endif()
    endforeach()
    set(tables "")
    set(tables_text "")
    set(table_ids "")
    set(tables_slang "")
    set(tables_width 0)
    set(tables_height 0)
    foreach (index RANGE 1 ${table_count})
        cmake_parse_arguments(TABLE "" "TABLE;FILL" "EXTENT" ${table_${index}})
        if (NOT TABLE_FILL)
            set(TABLE_FILL nullptr)
        endif()
        set(table "${TABLE_TABLE}")
        set(table_where "${where}: table ${table}")
        if (NOT table MATCHES "^[A-Z][A-Za-z0-9]*$")
            message(FATAL_ERROR "${table_where}: a table's name is an identifier that begins with a capital")
        endif()
        if (table IN_LIST tables)
            message(FATAL_ERROR "${table_where}: the set already has a table of that name")
        endif()
        if (TABLE_UNPARSED_ARGUMENTS OR NOT TABLE_FILL MATCHES "^[A-Za-z_][A-Za-z0-9_]*$" OR
                NOT "${TABLE_EXTENT}" MATCHES "^[1-9][0-9]*;[1-9][0-9]*$")
            message(FATAL_ERROR "${table_where}: a table is TABLE <Table> EXTENT <width> <height>")
        endif()
        list(GET TABLE_EXTENT 0 width)
        list(GET TABLE_EXTENT 1 height)
        list(APPEND tables ${table})
        string(APPEND tables_text "    {\"${table}\", {0, ${tables_height}}, {${width}, ${height}}, ${TABLE_FILL}},\n")
        math(EXPR table_id "${index} - 1")
        string(APPEND table_ids "    k${name}Table${table} = ${table_id},\n")
        if (index GREATER standard_tables)
            string(APPEND tables_slang "static const RenderTable kRenderTable${table} = ")
            string(APPEND tables_slang "{float2(0, ${tables_height}), float2(${width}, ${height})};\n")
        endif()
        if (width GREATER tables_width)
            set(tables_width ${width})
        endif()
        math(EXPR tables_height "${tables_height} + ${height}")
    endforeach()

    # The types, numbered in the order of their declaration.
    set(types "")
    set(structures "")
    foreach (index RANGE 1 ${group_count})
        cmake_parse_arguments(TYPE "" "MATERIAL;STRUCT" "" ${group_${index}})
        set(type "${TYPE_MATERIAL}")
        set(type_where "${where}: material type ${type}")
        if (NOT type MATCHES "^[A-Z][A-Za-z0-9]*$")
            message(FATAL_ERROR "${type_where}: a type's name is an identifier that begins with a capital")
        endif()
        if (type IN_LIST types)
            message(FATAL_ERROR "${type_where}: the set already has a material type of that name")
        endif()
        if (TYPE_UNPARSED_ARGUMENTS OR NOT TYPE_STRUCT MATCHES "^[A-Za-z_][A-Za-z0-9_]*$")
            message(FATAL_ERROR "${type_where}: a type is MATERIAL <Type> STRUCT <structure>. STRUCT names the \
structure of the sources that implements IRenderMaterial (pr/render_surface.slang), which declares what the type reads")
        endif()
        list(APPEND types ${type})
        list(APPEND structures ${TYPE_STRUCT})
    endforeach()
    list(LENGTH types type_count)

    # The kinds of geometry, after the mesh's, numbered in the order of their declaration.
    set(kinds Mesh)
    set(kind_structures "")
    set(kind_triangles "")
    set(geometry_indices "")
    if (geometry_count GREATER 0)
        foreach (index RANGE 1 ${geometry_count})
            list(APPEND geometry_indices ${index})
        endforeach()
    endif()
    foreach (index IN LISTS geometry_indices)
        cmake_parse_arguments(KIND "TRIANGLES" "GEOMETRY;STRUCT" "" ${geometry_${index}})
        set(kind "${KIND_GEOMETRY}")
        set(kind_where "${where}: geometry ${kind}")
        if (NOT kind MATCHES "^[A-Z][A-Za-z0-9]*$")
            message(FATAL_ERROR "${kind_where}: a geometry's kind is an identifier that begins with a capital")
        endif()
        if (kind IN_LIST kinds)
            message(FATAL_ERROR "${kind_where}: the set already has a geometry of that kind")
        endif()
        if (KIND_UNPARSED_ARGUMENTS OR NOT KIND_STRUCT MATCHES "^[A-Za-z_][A-Za-z0-9_]*$")
            message(FATAL_ERROR "${kind_where}: a geometry is GEOMETRY <Kind> STRUCT <structure> [TRIANGLES]. STRUCT \
names the structure of the sources that implements IRenderGeometry (pr/render_geometry.slang)")
        endif()
        list(APPEND kinds ${kind})
        list(APPEND kind_structures ${KIND_STRUCT})
        if (KIND_TRIANGLES)
            list(APPEND kind_triangles 1)
        else()
            list(APPEND kind_triangles 0)
        endif()
    endforeach()

    set(directory ${CMAKE_CURRENT_BINARY_DIR}/render_shaders/${name})
    string(SUBSTRING ${name} 0 1 first)
    string(SUBSTRING ${name} 1 -1 rest)
    string(TOLOWER ${first} first)
    set(function ${first}${rest}ShaderSet)

    # ------------------------------------------------------------------------------------------------------------------
    # The set's sources, which the check and the passes compile: the library's material types, which every set may
    # list, and the set's own. The check writes the passes' sources from what it reflects of the types.
    set(banner "// Generated by pr_render_shaders (render_shaders.cmake) for the shader set ${name}. Do not edit.\n")
    set(text "${banner}//\n// The sources of the set's material types and shading models.\n\n#pragma once\n\n")
    string(APPEND text "#include \"pr/render_material.slang\"\n#include \"pr/render_shading.slang\"\n")
    string(APPEND text "#include \"pr/render_material_khronos_pbr.slang\"\n#include \"pr/render_material_unlit.slang\"\n")
    string(APPEND text "#include \"pr/render_material_khronos_pbr_layered.slang\"\n")
    string(APPEND text "#include \"pr/render_material_usd_preview.slang\"\n")
    string(APPEND text "#include \"pr/render_material_openpbr.slang\"\n")
    if (tables_slang)
        string(APPEND text "\n// The set's tables: where each lies in the texture of the tables, and its extent.\n")
        string(APPEND text "${tables_slang}\n")
    endif()
    foreach (source IN LISTS sources)
        string(APPEND text "#include \"${source}\"\n")
    endforeach()
    file(CONFIGURE OUTPUT ${directory}/render_shader_sources.slang CONTENT "${text}" @ONLY)

    set(all_includes ${directory} ${includes} ${passes} ${user_includes})
    list(JOIN all_includes "|" joined_includes)
    list(JOIN targets "|" joined_targets)
    set(layout ${directory}/${name}ShadersLayout.h)
    set(set_header ${directory}/include/render_shaders/${name}Shaders.h)
    set(generated ${directory}/render_shader_set.slang ${directory}/render_shader_set.cmake)
    # What the check reads, in a file, so that a test of a set's mistakes runs the check as the build does.
    file(CONFIGURE OUTPUT ${directory}/check/arguments.cmake CONTENT
"set(SLANGC \"${slangc}\")
set(INCLUDES \"${all_includes}\")
set(SOURCES \"${sources}\")
set(DEFINES \"${SET_DEFINES}\")
set(NAME ${name})
set(TYPES \"${types}\")
set(STRUCTURES \"${structures}\")
set(KINDS \"${kinds}\")
set(KIND_STRUCTURES \"${kind_structures}\")
set(KIND_TRIANGLES \"${kind_triangles}\")
set(TABLE_IDS \"${table_ids}    k${name}TableCount = ${table_count},\n\")
set(FUNCTION ${function})
set(DIRECTORY \"${directory}/check\")
" @ONLY)
    # The check's compiler writes no dependencies, so the check depends on every Slang source of the directories that
    # the set's sources include from, as the material types that it reflects are there.
    set(included_sources "")
    foreach (include IN LISTS includes passes)
        file(GLOB found CONFIGURE_DEPENDS ${include}/pr/*.slang ${include}/*.slang)
        list(APPEND included_sources ${found})
    endforeach()
    add_custom_command(OUTPUT ${layout} ${set_header} ${generated}
        COMMAND ${CMAKE_COMMAND} -DARGUMENTS=${directory}/check/arguments.cmake -DHEADER=${layout}
            -DDEPFILE=${layout}.d -P ${check}
        DEPENDS ${check} ${scripts}/shader_reflect.cmake ${directory}/check/arguments.cmake
            ${directory}/render_shader_sources.slang ${sources} ${included_sources}
        DEPFILE ${layout}.d
        COMMENT "Checking the shader set ${name}"
        VERBATIM)

    # ------------------------------------------------------------------------------------------------------------------
    # The source that defines the set, from the check's data of its types.
    file(CONFIGURE OUTPUT ${directory}/${name}Shaders.cpp CONTENT
"// Generated by pr_render_shaders (render_shaders.cmake) for the shader set ${name}. Do not edit.

#include \"render_shaders/${name}Shaders.h\"

#include \"${name}ShadersLayout.h\"

namespace {

const PrRenderTable kTables[] = {
${tables_text}};

const PrRenderShaderSet kSet = {
    \"${name}\",
    kMaterialTypes,
    ${type_count},
    kLayouts,
    sizeof(kLayouts) / sizeof(kLayouts[0]),
    kVariants,
    sizeof(kVariants) / sizeof(kVariants[0]),
    kGeometryKinds,
    sizeof(kGeometryKinds) / sizeof(kGeometryKinds[0]),
    kGeometries,
    sizeof(kGeometries) / sizeof(kGeometries[0]),
    kShaderCount,
    kTables,
    ${table_count},
    {${tables_width}, ${tables_height}},
};

} // namespace

const PrRenderShaderSet* ${function}(void) {
    return &kSet;
}
" @ONLY)
    set(_pr_render_set_sources ${directory}/${name}Shaders.cpp ${layout} ${set_header} PARENT_SCOPE)
    set(_pr_render_set_directory ${directory} PARENT_SCOPE)
    # What a pass of a frame renderer compiles with: the set's directory, which holds its Slang and its description,
    # the directories that its sources include from, its definitions and its precision, and the check that writes them.
    set_target_properties(${target} PROPERTIES
        PR_RENDER_SET_NAME ${name}
        PR_RENDER_SET_DIRECTORY ${directory}
        PR_RENDER_SET_INCLUDES "${user_includes}"
        PR_RENDER_SET_DEFINES "${SET_DEFINES}"
        PR_RENDER_SET_PRECISE "${SET_PRECISE_MATH}"
        PR_RENDER_SET_CHECKED ${layout})
endfunction()

function(pr_render_shaders target name)
    set(arguments ${ARGN})
    set(exclude "")
    if ("EXCLUDE_FROM_ALL" IN_LIST arguments)
        list(REMOVE_ITEM arguments EXCLUDE_FROM_ALL)
        set(exclude EXCLUDE_FROM_ALL)
    endif()
    add_library(${target} STATIC ${exclude})
    _pr_render_shader_set(${target} ${name} ${arguments})
    target_sources(${target} PRIVATE ${_pr_render_set_sources})
    # The targets that link the set see its header alone. The source that defines the set also includes the libraries.
    target_include_directories(${target} PUBLIC ${_pr_render_set_directory}/include PRIVATE ${_pr_render_set_directory})
    target_link_libraries(${target} PUBLIC prax::render)
    # The engine's own shader sets build with its warnings. An application that uses Prax as a dependency has no
    # pr_warnings target.
    if (TARGET pr_warnings)
        target_link_libraries(${target} PRIVATE pr_warnings)
    endif()
endfunction()

# Adds a shader set, of pr_render_shaders' arguments, to a library of the engine's, which holds it and is installed with
# it: lib/render's own set, which a renderer that is created with no set draws with (prRenderShaderSetLibrary), and the
# set of a library that creates renderers of its own. An application's set is a library of its own (pr_render_shaders).
function(_pr_render_library_shaders target name)
    _pr_render_shader_set(${target} ${name} ${ARGN})
    target_sources(${target} PRIVATE ${_pr_render_set_sources})
    target_include_directories(${target} PRIVATE ${_pr_render_set_directory}/include)
    set_source_files_properties(${_pr_render_set_directory}/${name}Shaders.cpp PROPERTIES
        INCLUDE_DIRECTORIES ${_pr_render_set_directory})
endfunction()

function(pr_render_pass_shaders target name)
    set(where "pr_render_pass_shaders(${target} ${name})")
    if (NOT name MATCHES "^[A-Z][A-Za-z0-9]*$")
        message(FATAL_ERROR "${where}: the pass's name is an identifier that begins with a capital")
    endif()
    # The arguments before the first group are the pass's own. Each group is one entry point's kind and its words.
    set(head "")
    set(groups "")
    set(group "")
    foreach (argument IN LISTS ARGN)
        if (argument MATCHES "^(VERTEX_PER_GEOMETRY|FRAGMENT_PER_GEOMETRY|FRAGMENT_PER_SHADER|VERTEX_PER_TRIANGLES|\
FRAGMENT_PER_TRIANGLES|FRAGMENT_PER_SHADER_TRIANGLES|MODEL_DISPATCH|TRIANGLES_DISPATCH)$")
            if (group)
                list(JOIN group "|" joined)
                list(APPEND groups "${joined}")
            endif()
            set(group "${argument}")
        elseif (group)
            list(APPEND group "${argument}")
        else()
            list(APPEND head "${argument}")
        endif()
    endforeach()
    if (group)
        list(JOIN group "|" joined)
        list(APPEND groups "${joined}")
    endif()
    cmake_parse_arguments(PASS "RAYS" "SET;SLOTS" "SOURCE;INCLUDE" ${head})
    if (PASS_UNPARSED_ARGUMENTS OR NOT PASS_SET OR NOT PASS_SOURCE)
        message(FATAL_ERROR "${where}: a pass is SET <set target> SOURCE <file>, and its groups of entry points")
    endif()
    get_target_property(set_directory ${PASS_SET} PR_RENDER_SET_DIRECTORY)
    if (NOT set_directory)
        message(FATAL_ERROR "${where}: ${PASS_SET} holds no shader set (pr_render_shaders)")
    endif()
    foreach (group IN LISTS groups)
        string(REPLACE "|" ";" words "${group}")
        list(LENGTH words count)
        list(GET words 0 kind)
        if (kind MATCHES "^VERTEX" AND NOT count EQUAL 2)
            message(FATAL_ERROR "${where}: ${kind} takes <prefix>")
        elseif (NOT kind MATCHES "^VERTEX" AND count LESS 3)
            message(FATAL_ERROR "${where}: ${kind} takes <prefix> <function>")
        endif()
    endforeach()
    get_target_property(set_includes ${PASS_SET} PR_RENDER_SET_INCLUDES)
    get_target_property(set_defines ${PASS_SET} PR_RENDER_SET_DEFINES)
    get_target_property(precise ${PASS_SET} PR_RENDER_SET_PRECISE)
    get_target_property(checked ${PASS_SET} PR_RENDER_SET_CHECKED)
    get_property(scripts GLOBAL PROPERTY PR_RENDER_SHADER_SCRIPTS)
    get_property(includes GLOBAL PROPERTY PR_RENDER_SHADER_INCLUDES)
    get_property(generator GLOBAL PROPERTY PR_RENDER_PASS_GENERATOR)
    get_property(targets GLOBAL PROPERTY PR_SHADER_TARGETS)
    get_property(metal_sdk GLOBAL PROPERTY PR_SHADER_METAL_SDK)
    pr_slangc(slangc)
    set(source "")
    foreach (file IN LISTS PASS_SOURCE)
        cmake_path(ABSOLUTE_PATH file NORMALIZE)
        if (NOT EXISTS "${file}")
            message(FATAL_ERROR "${where}: no source at ${file}")
        endif()
        list(APPEND source "${file}")
    endforeach()
    set(slot_header "")
    if (PASS_SLOTS)
        set(slot_header "${PASS_SLOTS}")
        cmake_path(ABSOLUTE_PATH slot_header NORMALIZE)
        if (NOT EXISTS "${slot_header}")
            message(FATAL_ERROR "${where}: no header of slots at ${slot_header}")
        endif()
    endif()
    set(pass_includes "")
    foreach (include IN LISTS PASS_INCLUDE)
        cmake_path(ABSOLUTE_PATH include NORMALIZE)
        list(APPEND pass_includes "${include}")
    endforeach()

    # The pass's source and the names of its entry points, which the set's description gives the layouts and the
    # variants of.
    set(directory ${CMAKE_CURRENT_BINARY_DIR}/render_passes/${name})
    set(pass_source ${directory}/${name}Pass.slang)
    set(entries ${directory}/${name}Entries.h)
    file(CONFIGURE OUTPUT ${directory}/arguments.cmake CONTENT
"set(NAME ${name})
set(SET \"${set_directory}/render_shader_set.cmake\")
set(SLOT_HEADER \"${slot_header}\")
set(SOURCES \"${source}\")
set(GROUPS \"${groups}\")
" @ONLY)
    add_custom_command(OUTPUT ${pass_source} ${entries}
        COMMAND ${CMAKE_COMMAND} -DARGUMENTS=${directory}/arguments.cmake -DPASS=${pass_source} -DENTRIES=${entries}
            -P ${generator}
        DEPENDS ${generator} ${directory}/arguments.cmake ${checked} ${source}
        COMMENT "Writing the pass ${name} for its shader set"
        VERBATIM)

    # The libraries: for a device with bindless, and with SLOTS for the slots alone.
    set(all_includes ${set_directory} ${includes} ${set_includes} ${pass_includes})
    list(JOIN all_includes "|" joined_includes)
    list(JOIN targets "|" joined_targets)
    set(headers "")
    set(tiers Handle)
    if (PASS_SLOTS)
        list(APPEND tiers Slot)
    endif()
    if (PASS_RAYS)
        list(APPEND tiers Ray)
    endif()
    set(library_text "")
    foreach (tier IN LISTS tiers)
        set(variable k${name}${tier}Shaders)
        set(header ${directory}/${variable}.h)
        set(defines ${set_defines})
        if (tier STREQUAL "Slot")
            list(APPEND defines PR_RENDER_SLOTS)
        elseif (tier STREQUAL "Ray")
            list(APPEND defines PR_RENDER_RAYS_HARDWARE)
        endif()
        list(JOIN defines "|" defines)
        add_custom_command(OUTPUT ${header}
            COMMAND ${CMAKE_COMMAND} -DSLANGC=${slangc} -DTARGETS=${joined_targets} -DVARIABLE=${variable}
                -DMETAL_SDK=${metal_sdk} -DINCLUDES=${joined_includes} -DDEFINES=${defines} -DPRECISE=${precise}
                -DSOURCE=${pass_source} -DHEADER=${header} -DDEPFILE=${header}.d
                -DSCRATCH=${directory}/${variable} -DROOT=${directory} -P ${scripts}/shader_library.cmake
            DEPENDS ${pass_source} ${scripts}/shader_library.cmake ${scripts}/shader_reflect.cmake
            DEPFILE ${header}.d
            COMMENT "Compiling the pass ${name} for its shader set"
            VERBATIM)
        list(APPEND headers ${header})
        string(APPEND library_text "#include \"${variable}.h\"\n")
    endforeach()
    file(CONFIGURE OUTPUT ${directory}/${name}Pass.h CONTENT
"// Generated by pr_render_pass_shaders (render_shaders.cmake) for the pass ${name}. Do not edit.
//
// The pass's shader libraries, and the names of its entry points.

#pragma once

${library_text}#include \"${name}Entries.h\"
" @ONLY)
    target_sources(${target} PRIVATE ${directory}/${name}Pass.h ${entries} ${headers})
    target_include_directories(${target} PRIVATE ${directory})
    # The set's check writes what the pass's source includes.
    if (NOT PASS_SET STREQUAL target)
        add_dependencies(${target} ${PASS_SET})
    endif()
endfunction()

# A probe volume's trace compiled with a shader set (pr/render_probes.h).
#
#   pr_render_probe_shaders(<target> SET <set target> [EXCLUDE_FROM_ALL])
#
# compiles the trace of a probe volume, which calls a set's materials, for a device with bindless that traces the scene
# in buffers and for one with ray queries, with the set of <set target> (pr_render_shaders), and adds the static library
# <target>, which holds them. Its sources include "render_shaders/<Name>ProbeShaders.h", which declares
# <name>ProbeShaders, the function that returns them for the set <Name>, which a volume of a renderer of that set is
# created with (prRenderProbeVolumeCreate). The library links prax::render and the set.

# Adds the trace for the set of `set` to `target`, and the source of the function that returns it, whose header the
# targets that link `target` see if `scope` is PUBLIC.
function(_pr_render_probe_passes target set scope)
    get_target_property(name ${set} PR_RENDER_SET_NAME)
    if (NOT name)
        message(FATAL_ERROR "pr_render_probe_shaders(${target}): ${set} holds no shader set (pr_render_shaders)")
    endif()
    get_property(passes GLOBAL PROPERTY PR_RENDER_SHADER_PASSES)
    pr_render_pass_shaders(${target} ${name}ProbeTrace SET ${set} SOURCE ${passes}/render/src/render_probe_trace.slang
        RAYS TRIANGLES_DISPATCH probeShadeContent probeShadeOf RETURNS float4 PARAMETERS uint4 uint uint RenderRayPoint uint)

    string(SUBSTRING ${name} 0 1 first)
    string(SUBSTRING ${name} 1 -1 rest)
    string(TOLOWER ${first} first)
    set(directory ${CMAKE_CURRENT_BINARY_DIR}/render_probe_shaders/${name})
    file(CONFIGURE OUTPUT ${directory}/include/render_shaders/${name}ProbeShaders.h CONTENT
"// Generated by pr_render_probe_shaders (render_shaders.cmake) for the shader set ${name}. Do not edit.

#pragma once

#include \"pr/render_probes.h\"

#if defined(__cplusplus)
extern \"C\" {
#endif

// Returns a probe volume's trace compiled with the set, which a volume is created with (prRenderProbeVolumeCreate).
const PrRenderProbeShaders* PR_NONNULL ${first}${rest}ProbeShaders(void);

#if defined(__cplusplus)
}
#endif
" @ONLY)
    file(CONFIGURE OUTPUT ${directory}/${name}ProbeShaders.cpp CONTENT
"// Generated by pr_render_probe_shaders (render_shaders.cmake) for the shader set ${name}. Do not edit.

#include \"render_shaders/${name}ProbeShaders.h\"

#include \"render_shaders/${name}Shaders.h\"

#include \"${name}ProbeTracePass.h\"

const PrRenderProbeShaders* ${first}${rest}ProbeShaders(void) {
    static const PrRenderProbeShaders shaders = {
        ${first}${rest}ShaderSet(),
        {k${name}ProbeTraceHandleShaders, sizeof(k${name}ProbeTraceHandleShaders)},
        {k${name}ProbeTraceRayShaders, sizeof(k${name}ProbeTraceRayShaders)},
    };
    return &shaders;
}
" @ONLY)
    get_target_property(set_directory ${set} PR_RENDER_SET_DIRECTORY)
    target_sources(${target} PRIVATE ${directory}/${name}ProbeShaders.cpp)
    target_include_directories(${target} ${scope} $<BUILD_INTERFACE:${directory}/include>
        PRIVATE ${set_directory}/include)
endfunction()

function(pr_render_probe_shaders target)
    cmake_parse_arguments(PARSE_ARGV 1 PROBE "EXCLUDE_FROM_ALL" "SET" "")
    if (PROBE_UNPARSED_ARGUMENTS OR NOT PROBE_SET)
        message(FATAL_ERROR "pr_render_probe_shaders(${target}): the arguments are SET <set target>")
    endif()
    set(exclude "")
    if (PROBE_EXCLUDE_FROM_ALL)
        set(exclude EXCLUDE_FROM_ALL)
    endif()
    add_library(${target} STATIC ${exclude})
    _pr_render_probe_passes(${target} ${PROBE_SET} PUBLIC)
    target_link_libraries(${target} PUBLIC prax::render ${PROBE_SET})
    if (TARGET pr_warnings)
        target_link_libraries(${target} PRIVATE pr_warnings)
    endif()
endfunction()
