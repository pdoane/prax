# libavif, the AVIF library that lib/image's AVIF codec is compared with. It is fetched for the development build alone
# and built from its sources in C, as its own build compiles them without libyuv and libsharpyuv, with dav1d as its
# decoder: the dav1d that tools/suite/av1 builds, which decodes the same on every processor. Without libyuv, libavif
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
    pr_third_party(${name})
endfunction()

libavif_library(libavif_reference dav1d_reference)
# libavif over dav1d with its assembly, as a player builds them, which the av1 benchmark measures
# (tools/bench/av1_bench.cpp).
if (TARGET dav1d_asm)
    libavif_library(libavif_asm dav1d_asm)
endif()

# The harness of the avif suite (tools/suite/avif.py), over AVIF files.
pr_harness(avif_compare prax::image avif_compare.cpp)
target_link_libraries(avif_compare PRIVATE libavif_reference prax::core_cpp)
