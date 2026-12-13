# lib/av1 beside dav1d, and lib/image's AVIF codec beside libavif (compare/av1.py).
#
# dav1d, the AV1 decoder that lib/av1's decoder is compared with, is built from its sources, its templates compiled once
# for 8-bit pictures and once for 16-bit ones, as its own build compiles them. dav1d_reference is its C alone, without
# its assembly, so that it decodes the same on every processor. dav1d_asm, where the build can assemble dav1d's assembly
# for the processor, is dav1d as a player builds it, which the speed comparison measures beside the C (av1_speed.cpp):
# its 64-bit Arm assembly, which the C compiler assembles, or its x86-64 assembly, which NASM assembles. The two define
# the same symbols, so a program links one or the other.
pr_dependency_available(dav1d)
find_package(Threads REQUIRED)
include(CheckCSourceCompiles)

if (WIN32)
    set(dav1d_posix 0)
    set(dav1d_windows "#define _WIN32_WINNT 0x0601\n#define UNICODE 1\n#define _UNICODE 1\n")
    string(APPEND dav1d_windows "#define _CRT_DECLARE_NONSTDC_NAMES 1\n")
else()
    set(dav1d_posix 1)
    set(dav1d_windows "")
endif()

# Sets `out` to 1 if the C compiler assembles `directives`, lines of assembly, and to 0 if not.
function(dav1d_check_assembly out directives)
    # check_c_source_compiles is a macro, which reads escapes in its arguments once more.
    string(REPLACE "\n" "\\\\n" lines "${directives}")
    check_c_source_compiles("int main(void) { __asm__(\"${lines}\\\\n\"); return 0; }" ${out})
    if (${out})
        set(${out} 1 PARENT_SCOPE)
    else()
        set(${out} 0 PARENT_SCOPE)
    endif()
endfunction()

# The configuration of dav1d's 64-bit Arm assembly, as its meson.build checks what the assembler accepts: the highest
# .arch level, with the +crc that Clang before 17 needs for the directive to take effect at once, and the .arch_extension
# directive and the instructions of each extension. dav1d dispatches to an extension's code only on a processor that
# has the extension. MSVC's assemblers do not read GNU syntax, which dav1d's build converts with gas-preprocessor.
set(dav1d_asm_config "")
if (CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64|ARM64)$" AND NOT WIN32)
    dav1d_check_assembly(dav1d_as_arch ".arch armv8-a")
    if (dav1d_as_arch)
        set(level armv8-a)
        foreach (candidate armv8.2-a armv8.4-a armv8.6-a)
            string(MAKE_C_IDENTIFIER "dav1d_as_${candidate}" check)
            dav1d_check_assembly(${check} ".arch ${candidate}")
            if (${check})
                set(level ${candidate})
            endif()
        endforeach()
        dav1d_check_assembly(dav1d_as_crc ".arch ${level}+crc")
        if (dav1d_as_crc)
            string(APPEND level +crc)
        endif()
        string(APPEND dav1d_asm_config "#define HAVE_AS_FUNC 0\n#define HAVE_AS_ARCH_DIRECTIVE 1\n"
            "#define AS_ARCH_LEVEL ${level}\n")
        foreach (extension dotprod i8mm sve sve2)
            if (extension STREQUAL "dotprod")
                set(instruction "udot v0.4s, v0.16b, v0.16b")
            elseif (extension STREQUAL "i8mm")
                set(instruction "usdot v0.4s, v0.16b, v0.16b")
            elseif (extension STREQUAL "sve")
                set(instruction "whilelt p0.s, x0, x1")
            else()
                set(instruction "sqrdmulh z0.s, z0.s, z0.s")
            endif()
            dav1d_check_assembly(dav1d_as_archext_${extension} ".arch ${level}\n.arch_extension ${extension}")
            set(enable "")
            if (dav1d_as_archext_${extension})
                set(enable ".arch_extension ${extension}\n")
            endif()
            dav1d_check_assembly(dav1d_as_${extension} ".arch ${level}\n${enable}${instruction}")
            string(TOUPPER ${extension} upper)
            string(APPEND dav1d_asm_config
                "#define HAVE_AS_ARCHEXT_${upper}_DIRECTIVE ${dav1d_as_archext_${extension}}\n"
                "#define HAVE_${upper} ${dav1d_as_${extension}}\n")
        endforeach()
        # The assembly's symbols carry the leading underscore that C's have on Apple's platforms.
        if (APPLE)
            string(APPEND dav1d_asm_config "#define PREFIX 1\n")
        endif()
    endif()
endif()

# The configuration of dav1d's x86-64 assembly, which NASM assembles, as dav1d's meson.build writes config.asm. The
# build targets x86-64-v3, so the assembly of SSE encodes as AVX does. NASM is found on the path, and on Windows, where
# no package manager installs it for the build, it is fetched. dav1d dispatches to each instruction set's code only on
# a processor that has it.
set(dav1d_nasm "")
if (CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
    find_program(PR_NASM nasm)
    if (PR_NASM)
        set(dav1d_nasm ${PR_NASM})
    elseif (CMAKE_HOST_WIN32)
        pr_dependency_available(nasm_windows)
        set(dav1d_nasm ${nasm_windows_SOURCE_DIR}/nasm.exe)
    endif()
endif()
if (dav1d_nasm)
    set(dav1d_nasm_dir ${CMAKE_CURRENT_BINARY_DIR}/dav1d_nasm)
    set(dav1d_nasm_prefix "")
    if (APPLE)
        set(dav1d_nasm_format macho64)
        set(dav1d_nasm_prefix "%define PREFIX 1\n")
    elseif (WIN32)
        set(dav1d_nasm_format win64)
    else()
        set(dav1d_nasm_format elf64)
    endif()
    file(CONFIGURE OUTPUT ${dav1d_nasm_dir}/config.asm CONTENT "%define private_prefix dav1d
%define ARCH_X86_64 1
%define ARCH_X86_32 0
%define PIC 1
%define FORCE_VEX_ENCODING 1
%define STACK_ALIGNMENT 16
${dav1d_nasm_prefix}")
endif()

# Assembles dav1d's x86-64 assembly files `sources` with NASM, and sets `out` to their objects.
function(dav1d_nasm_objects out)
    set(objects "")
    foreach (source IN LISTS ARGN)
        get_filename_component(base ${source} NAME_WE)
        set(object ${dav1d_nasm_dir}/${base}.obj)
        add_custom_command(OUTPUT ${object}
            COMMAND ${dav1d_nasm} -f ${dav1d_nasm_format} -I ${dav1d_SOURCE_DIR}/src/ -I ${dav1d_nasm_dir}/
                -MQ ${object} -MD ${object}.d ${source} -o ${object}
            DEPENDS ${source} ${dav1d_nasm_dir}/config.asm
            DEPFILE ${object}.d
            COMMENT "Assembling dav1d's ${base}.asm"
            VERBATIM)
        list(APPEND objects ${object})
    endforeach()
    set(${out} ${objects} PARENT_SCOPE)
endfunction()

# Builds dav1d as the static library `name`, with its assembly for the processor if `asm` is true, and without any
# assembly otherwise. Its configuration names no processor without assembly, so that only the C code is built.
function(dav1d_library name asm)
    set(config ${CMAKE_CURRENT_BINARY_DIR}/${name}_config)
    set(arch "#define HAVE_ASM 0\n#define ARCH_AARCH64 0\n#define ARCH_X86 0\n#define ARCH_X86_64 0\n")
    if (asm AND dav1d_nasm)
        set(arch "#define HAVE_ASM 1\n#define ARCH_AARCH64 0\n#define ARCH_X86 1\n#define ARCH_X86_64 1\n")
    elseif (asm)
        set(arch "#define HAVE_ASM 1\n#define ARCH_AARCH64 1\n#define ARCH_X86 0\n#define ARCH_X86_64 0\n${dav1d_asm_config}")
    endif()
    file(CONFIGURE OUTPUT ${config}/config.h CONTENT "#pragma once
${dav1d_windows}#define CONFIG_8BPC 1
#define CONFIG_16BPC 1
#define CONFIG_ASM_DEBUG 0
#define CONFIG_LOG 0
${arch}#define TRIM_DSP_FUNCTIONS 0
#define ENDIANNESS_BIG 0
#define ARCH_ARM 0
#define ARCH_LOONGARCH 0
#define ARCH_LOONGARCH32 0
#define ARCH_LOONGARCH64 0
#define ARCH_PPC64LE 0
#define ARCH_RISCV 0
#define ARCH_RV32 0
#define ARCH_RV64 0
#define ARCH_X86_32 0
#define HAVE_ALIGNED_ALLOC 0
#define HAVE_MEMALIGN 0
#define HAVE_POSIX_MEMALIGN ${dav1d_posix}
#define HAVE_UNISTD_H ${dav1d_posix}
#define HAVE_SYS_TYPES_H 1
#define HAVE_IO_H 0
#define HAVE_CLOCK_GETTIME ${dav1d_posix}
#define HAVE_SIGACTION 0
#define HAVE_DLSYM 0
#define HAVE_GETAUXVAL 0
#define HAVE_ELF_AUX_INFO 0
#define HAVE_PTHREAD_NP_H 0
#define HAVE_PTHREAD_GETAFFINITY_NP 0
#define HAVE_PTHREAD_SETAFFINITY_NP 0
#define HAVE_PTHREAD_SETNAME_NP 0
#define HAVE_PTHREAD_SET_NAME_NP 0
#define HAVE_C11_GENERIC 1
")
    file(CONFIGURE OUTPUT ${config}/vcs_version.h CONTENT "#pragma once\n#define DAV1D_VERSION \"1.5.5\"\n")

    set(includes ${config} ${dav1d_SOURCE_DIR} ${dav1d_SOURCE_DIR}/include ${dav1d_SOURCE_DIR}/include/dav1d)
    if (MSVC)
        list(APPEND includes ${dav1d_SOURCE_DIR}/include/compat/msvc)
    endif()

    foreach (bits 8 16)
        add_library(${name}_${bits} OBJECT
            ${dav1d_SOURCE_DIR}/src/cdef_apply_tmpl.c ${dav1d_SOURCE_DIR}/src/cdef_tmpl.c
            ${dav1d_SOURCE_DIR}/src/fg_apply_tmpl.c ${dav1d_SOURCE_DIR}/src/filmgrain_tmpl.c
            ${dav1d_SOURCE_DIR}/src/ipred_prepare_tmpl.c ${dav1d_SOURCE_DIR}/src/ipred_tmpl.c
            ${dav1d_SOURCE_DIR}/src/itx_tmpl.c ${dav1d_SOURCE_DIR}/src/lf_apply_tmpl.c
            ${dav1d_SOURCE_DIR}/src/loopfilter_tmpl.c ${dav1d_SOURCE_DIR}/src/looprestoration_tmpl.c
            ${dav1d_SOURCE_DIR}/src/lr_apply_tmpl.c ${dav1d_SOURCE_DIR}/src/mc_tmpl.c
            ${dav1d_SOURCE_DIR}/src/recon_tmpl.c)
        target_compile_definitions(${name}_${bits} PRIVATE BITDEPTH=${bits})
        target_include_directories(${name}_${bits} PRIVATE ${includes})
        set_target_properties(${name}_${bits} PROPERTIES C_STANDARD 11)
        if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
            target_compile_definitions(${name}_${bits} PRIVATE _GNU_SOURCE)
        endif()
        compare_third_party(${name}_${bits})
    endforeach()

    set(sources cdf.c cpu.c ctx.c data.c decode.c dequant_tables.c getbits.c intra_edge.c itx_1d.c lf_mask.c lib.c log.c
        mem.c msac.c obu.c pal.c picture.c qm.c ref.c refmvs.c scan.c tables.c thread_task.c warpmv.c wedge.c)
    if (WIN32)
        list(APPEND sources win32/thread.c)
    endif()
    # The assembly of both depths, as dav1d's src/meson.build lists it: every x86 file, but filmgrain_common.asm, which
    # the film grain files include; and the Arm files, of which itx.S holds both depths' entry points.
    set(objects "")
    if (asm AND dav1d_nasm)
        list(APPEND sources x86/cpu.c)
        file(GLOB nasm_sources ${dav1d_SOURCE_DIR}/src/x86/*.asm)
        list(FILTER nasm_sources EXCLUDE REGEX "filmgrain_common\\.asm$")
        dav1d_nasm_objects(objects ${nasm_sources})
    elseif (asm)
        list(APPEND sources arm/cpu.c arm/64/itx.S arm/64/lf_mask.S arm/64/looprestoration_common.S arm/64/msac.S
            arm/64/refmvs.S arm/64/cdef.S arm/64/filmgrain.S arm/64/ipred.S arm/64/loopfilter.S
            arm/64/looprestoration.S arm/64/mc.S arm/64/mc_dotprod.S arm/64/cdef16.S arm/64/filmgrain16.S
            arm/64/ipred16.S arm/64/itx16.S arm/64/loopfilter16.S arm/64/looprestoration16.S arm/64/mc16.S
            arm/64/mc16_sve.S)
    endif()
    list(TRANSFORM sources PREPEND ${dav1d_SOURCE_DIR}/src/)
    add_library(${name} STATIC ${sources} ${objects} $<TARGET_OBJECTS:${name}_8> $<TARGET_OBJECTS:${name}_16>)
    target_include_directories(${name} PRIVATE ${includes})
    target_include_directories(${name} SYSTEM PUBLIC ${dav1d_SOURCE_DIR}/include)
    target_link_libraries(${name} PRIVATE Threads::Threads)
    set_target_properties(${name} PROPERTIES C_STANDARD 11)
    if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_compile_definitions(${name} PRIVATE _GNU_SOURCE)
    endif()
    compare_third_party(${name})
endfunction()

dav1d_library(dav1d_reference OFF)
if (dav1d_nasm)
    dav1d_library(dav1d_asm ON)
elseif (dav1d_asm_config)
    enable_language(ASM)
    dav1d_library(dav1d_asm ON)
endif()

# libavif, the AVIF library that lib/image's AVIF codec is compared with, is built from its sources in C, as its own
# build compiles them without libyuv and libsharpyuv, with dav1d as its decoder: dav1d_reference, which decodes the same
# on every processor. Without libyuv, libavif
# converts YUV to RGB with its own code, and scales with the copy of libyuv's scaler that it carries.
pr_dependency_available(libavif)

set(libavif_sources alpha.c avif.c codec_dav1d.c colr.c colrconvert.c diag.c exif.c gainmap.c io.c mem.c obu.c
    properties.c rawdata.c read.c reformat.c reformat_libsharpyuv.c reformat_libyuv.c sampletransform.c scale.c
    stream.c utils.c write.c)
list(TRANSFORM libavif_sources PREPEND ${libavif_SOURCE_DIR}/src/)
set(libyuv_sources scale.c scale_common.c scale_any.c row_common.c planar_functions.c)
list(TRANSFORM libyuv_sources PREPEND ${libavif_SOURCE_DIR}/third_party/libyuv/source/)

# Builds libavif as the static library `name`, decoding with the dav1d library `dav1d`.
function(libavif_library name dav1d)
    add_library(${name} STATIC ${libavif_sources} ${libyuv_sources})
    target_compile_definitions(${name} PRIVATE AVIF_CODEC_DAV1D=1)
    target_include_directories(${name} SYSTEM PUBLIC ${libavif_SOURCE_DIR}/include
                                          PRIVATE ${libavif_SOURCE_DIR}/third_party/libyuv/include)
    target_link_libraries(${name} PRIVATE ${dav1d})
    set_target_properties(${name} PROPERTIES C_STANDARD 11)
    if (NOT WIN32)
        target_link_libraries(${name} PRIVATE m)
    endif()
    compare_third_party(${name})
endfunction()

libavif_library(libavif_reference dav1d_reference)
# libavif over dav1d with its assembly, as a player builds them, which the speed comparison measures (av1_speed.cpp).
if (TARGET dav1d_asm)
    libavif_library(libavif_asm dav1d_asm)
endif()

# The agreement of lib/av1 with dav1d, over the av1 suite's cases (tools/suite/av1/av1_case.h), and of lib/image's AVIF
# codec with libavif, over the avif suite's files (tools/suite/avif/avif_image.h).
compare_program(av1_compare av1_compare.cpp ${PRAX_ROOT}/tools/suite/av1/av1_case.cpp)
target_link_libraries(av1_compare PRIVATE dav1d_reference prax::av1 prax::heif prax::core_cpp prax::file compare_files)
compare_program(avif_compare avif_compare.cpp ${PRAX_ROOT}/tools/suite/avif/avif_image.cpp)
target_link_libraries(avif_compare PRIVATE libavif_reference prax::image prax::image_builtin prax::core_cpp prax::file
    compare_files)

# The speed of each beside the other, over the av1 benchmark's cases (tools/bench/av1_cases.h): av1_speed with dav1d and
# libavif in C, and av1_speed_asm with dav1d's assembly, where the build assembles it, which a program cannot link
# beside dav1d's C.
compare_program(av1_speed av1_speed.cpp ${PRAX_ROOT}/tools/bench/av1_cases.cpp)
target_link_libraries(av1_speed PRIVATE dav1d_reference libavif_reference prax::av1 prax::heif prax::image
                                        prax::image_builtin prax::core_cpp)
target_compile_definitions(av1_speed PRIVATE PR_AV1_SPEED_ASM=0)
if (TARGET dav1d_asm)
    compare_program(av1_speed_asm av1_speed.cpp ${PRAX_ROOT}/tools/bench/av1_cases.cpp)
    target_link_libraries(av1_speed_asm PRIVATE dav1d_asm libavif_asm prax::av1 prax::heif prax::image
                                                prax::image_builtin prax::core_cpp)
    target_compile_definitions(av1_speed_asm PRIVATE PR_AV1_SPEED_ASM=1)
endif()
