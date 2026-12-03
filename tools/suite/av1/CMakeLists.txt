# dav1d, the AV1 decoder that lib/av1's decoder is compared with. It is fetched for the development build alone and
# built from its sources, its templates compiled once for 8-bit pictures and once for 16-bit ones, as its own build
# compiles them. dav1d_reference is its C alone, without its assembly, so that it decodes the same on every processor.
# dav1d_asm, where the build can assemble dav1d's assembly for the processor, is dav1d as a player builds it, which the
# av1 benchmark measures beside the C (tools/bench/av1_bench.cpp). The two define the same symbols, so a program links
# one or the other.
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

# Builds dav1d as the static library `name`, with its 64-bit Arm assembly if `asm` is true, and without any assembly
# otherwise. Its configuration names no processor without assembly, so that only the C code is built.
function(dav1d_library name asm)
    set(config ${CMAKE_CURRENT_BINARY_DIR}/${name}_config)
    set(arch "#define HAVE_ASM 0\n#define ARCH_AARCH64 0\n")
    if (asm)
        set(arch "#define HAVE_ASM 1\n#define ARCH_AARCH64 1\n${dav1d_asm_config}")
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
#define ARCH_X86 0
#define ARCH_X86_32 0
#define ARCH_X86_64 0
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
        pr_third_party(${name}_${bits})
    endforeach()

    set(sources cdf.c cpu.c ctx.c data.c decode.c dequant_tables.c getbits.c intra_edge.c itx_1d.c lf_mask.c lib.c log.c
        mem.c msac.c obu.c pal.c picture.c qm.c ref.c refmvs.c scan.c tables.c thread_task.c warpmv.c wedge.c)
    if (WIN32)
        list(APPEND sources win32/thread.c)
    endif()
    # The assembly of both depths, as dav1d's src/meson.build lists it. itx.S holds both depths' entry points.
    if (asm)
        list(APPEND sources arm/cpu.c arm/64/itx.S arm/64/lf_mask.S arm/64/looprestoration_common.S arm/64/msac.S
            arm/64/refmvs.S arm/64/cdef.S arm/64/filmgrain.S arm/64/ipred.S arm/64/loopfilter.S
            arm/64/looprestoration.S arm/64/mc.S arm/64/mc_dotprod.S arm/64/cdef16.S arm/64/filmgrain16.S
            arm/64/ipred16.S arm/64/itx16.S arm/64/loopfilter16.S arm/64/looprestoration16.S arm/64/mc16.S
            arm/64/mc16_sve.S)
    endif()
    list(TRANSFORM sources PREPEND ${dav1d_SOURCE_DIR}/src/)
    add_library(${name} STATIC ${sources} $<TARGET_OBJECTS:${name}_8> $<TARGET_OBJECTS:${name}_16>)
    target_include_directories(${name} PRIVATE ${includes})
    target_include_directories(${name} SYSTEM PUBLIC ${dav1d_SOURCE_DIR}/include)
    target_link_libraries(${name} PRIVATE Threads::Threads)
    set_target_properties(${name} PROPERTIES C_STANDARD 11)
    if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_compile_definitions(${name} PRIVATE _GNU_SOURCE)
    endif()
    pr_third_party(${name})
endfunction()

dav1d_library(dav1d_reference OFF)
if (dav1d_asm_config)
    enable_language(ASM)
    dav1d_library(dav1d_asm ON)
endif()

# The harness of the av1 suite (tools/suite/av1.py), over AVIF files' images and AV1 test vectors.
pr_harness(av1_compare prax::av1 av1_compare.cpp)
target_link_libraries(av1_compare PRIVATE dav1d_reference prax::heif prax::core_cpp)
