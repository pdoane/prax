# Slang's compiler, which compiles the shaders at build time: the release's binaries for the host. The build includes
# this file, and so does the installed package, whose consumers compile shaders of their own (pr_slang). PR_SLANGC names
# a slangc to use instead of the release's.

set(PR_SLANGC "" CACHE FILEPATH "The Slang compiler that builds the shaders, which the build fetches if this is empty")
if (CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
    set(_pr_slang_asset macos-aarch64.zip)
    set(_pr_slang_hash f6d6fe9cace17ee74836805786163d63ddf29ff1ff6c516b7eae59855af61cc3)
elseif (CMAKE_HOST_SYSTEM_NAME STREQUAL "Windows" AND CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "ARM64|arm64")
    set(_pr_slang_asset windows-aarch64.zip)
    set(_pr_slang_hash 3b74b69e1924d359d3626949b3cde0f6e65068a7b5eb2457e83a351697fe4e71)
elseif (CMAKE_HOST_SYSTEM_NAME STREQUAL "Windows")
    set(_pr_slang_asset windows-x86_64.zip)
    set(_pr_slang_hash dd0c4a86bd44cdb7e9cf712af0c8ebf2fff1bba19fa5e3c128ff87384e8ff17b)
elseif (CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
    set(_pr_slang_asset linux-aarch64.tar.gz)
    set(_pr_slang_hash b7d03e99de10caff973d45439159300d569d4220d2364eec34ffa7ef2a5baddd)
else()
    set(_pr_slang_asset linux-x86_64.tar.gz)
    set(_pr_slang_hash a877b75c6ec515f5d8bf66ea4bae4f0a5ba85050b9540c2046670285808347e6)
endif()
pr_dependency(slang
    URL https://github.com/shader-slang/slang/releases/download/v2026.22/slang-2026.22-${_pr_slang_asset}
    URL_HASH SHA256=${_pr_slang_hash}
    SOURCE_SUBDIR none
)

# The directory of this file and of the scripts that pr_slang runs, wherever the list that calls it is: a global
# property, as pr_resources' is (resources.cmake).
set_property(GLOBAL PROPERTY PR_SLANG_DIR ${CMAKE_CURRENT_LIST_DIR})

# Sets `out` to the path of slangc: PR_SLANGC, or the release's, which the first call fetches.
function(pr_slangc out)
    if (PR_SLANGC)
        set(${out} ${PR_SLANGC} PARENT_SCOPE)
        return()
    endif()
    get_property(slangc GLOBAL PROPERTY PR_SLANG_COMPILER)
    if (NOT slangc)
        pr_dependency_available(slang)
        set(slangc ${slang_SOURCE_DIR}/bin/slangc)
        if (CMAKE_HOST_WIN32)
            string(APPEND slangc .exe)
        endif()
        set_property(GLOBAL PROPERTY PR_SLANG_COMPILER ${slangc})
    endif()
    set(${out} ${slangc} PARENT_SCOPE)
endfunction()

# Records what every shader library is compiled for, which Prax's list and the installed package each call once: the
# TARGETS of shader_library.cmake, for the backends that the build of Prax has, METAL_SDK, the SDK that a metallib runs
# on, METAL_SOURCE, whether Metal's code is source, and INCLUDE, the directory of pr/gpu.slang.
#
#   pr_slang_options(TARGETS <target>... INCLUDE <directory> [METAL_SDK <sdk>] [METAL_SOURCE <bool>])
function(pr_slang_options)
    cmake_parse_arguments(PARSE_ARGV 0 OPTION "" "INCLUDE;METAL_SDK;METAL_SOURCE" "TARGETS")
    foreach (option IN ITEMS TARGETS INCLUDE METAL_SDK METAL_SOURCE)
        set_property(GLOBAL PROPERTY PR_SLANG_${option} "${OPTION_${option}}")
    endforeach()
endfunction()

# Shaders: Slang, compiled at build time into a shader library for each backend that the platform builds (Metal on Apple
# platforms, Direct3D 12 on Windows, and Vulkan where the build has it), by shader_library.cmake. A project that
# consumes Prax, from its source tree or its installed package, compiles its own shaders for lib/gpu the same way.
#
# `source` compiles into a header that holds the library's bytes as `const unsigned char <VARIABLE>[]`, which a source
# of the target includes by the path of the shader's directory under the project's lib, or under its root outside lib:
# "<module>/.../<VARIABLE>.h". A shader includes pr/gpu.slang, and INCLUDE names other directories that it includes
# from, and DEPENDS the files that it includes that the build generates. DEFINES names macros that the source is
# compiled with, each defined to 1, so that one source compiles into several libraries, each with a VARIABLE of its own.
#
# The command's output is a stamp it touches on every run, and the header is its byproduct, rewritten only when its
# bytes change: a source that includes the header recompiles only when the shader does, and a build tool that compares
# times (MSBuild), not only one that restats outputs (Ninja), sees the command as done once it has run, so a no-op
# rebuild compiles no shader.
#
# METAL_SOURCE keeps the library's Metal code as source, as PR_GPU_METAL_SHADER_SOURCE does for every library.
#
#   pr_slang(<target> <source> VARIABLE <name> [METAL_SOURCE] [INCLUDE <directory>...] [DEPENDS <file>...]
#            [DEFINES <macro>...])
function(pr_slang target source)
    cmake_parse_arguments(PARSE_ARGV 2 SLANG "METAL_SOURCE" "VARIABLE" "INCLUDE;DEPENDS;DEFINES")
    foreach (option IN ITEMS DIR TARGETS INCLUDE METAL_SDK METAL_SOURCE)
        get_property(build_${option} GLOBAL PROPERTY PR_SLANG_${option})
    endforeach()
    pr_slangc(slangc)
    set(metal_source OFF)
    if (SLANG_METAL_SOURCE OR build_METAL_SOURCE)
        set(metal_source ON)
    endif()
    cmake_path(ABSOLUTE_PATH source NORMALIZE)
    cmake_path(RELATIVE_PATH source BASE_DIRECTORY ${PROJECT_SOURCE_DIR} OUTPUT_VARIABLE relative)
    cmake_path(GET relative PARENT_PATH directory)
    string(REGEX REPLACE "^lib/" "" directory "${directory}")
    set(output ${PROJECT_BINARY_DIR}/slang/${directory}/${SLANG_VARIABLE})
    list(JOIN build_TARGETS "|" targets)
    set(includes ${build_INCLUDE} ${SLANG_INCLUDE})
    list(JOIN includes "|" includes)
    list(JOIN SLANG_DEFINES "|" defines)
    add_custom_command(OUTPUT ${output}.stamp
        BYPRODUCTS ${output}.h
        COMMAND ${CMAKE_COMMAND} -DSLANGC=${slangc} -DTARGETS=${targets} -DVARIABLE=${SLANG_VARIABLE}
            -DMETAL_SDK=${build_METAL_SDK} -DMETAL_SOURCE=${metal_source} -DINCLUDES=${includes} -DDEFINES=${defines}
            -DSOURCE=${source}
            -DHEADER=${output}.h -DSTAMP=${output}.stamp
            -DDEPFILE=${output}.stamp.d
            -DSCRATCH=${output} -DROOT=${PROJECT_SOURCE_DIR}
            -P ${build_DIR}/shader_library.cmake
        DEPENDS ${source} ${build_DIR}/shader_library.cmake ${build_DIR}/shader_reflect.cmake
            ${build_INCLUDE}/pr/gpu.slang ${SLANG_DEPENDS}
        DEPFILE ${output}.stamp.d
        COMMENT "Compiling ${relative}"
        VERBATIM)
    target_sources(${target} PRIVATE ${output}.stamp ${output}.h)
    target_include_directories(${target} PRIVATE ${PROJECT_BINARY_DIR}/slang)
endfunction()
