# lib/compress beside the reference libraries of its formats, and Apple's libcompression where the platform has it.

# The reference libraries, built from their sources: zlib without its gzip file functions, Brotli's decoder and
# encoder, and Zstandard without the assembly that its own build adds on some machines.
pr_dependency_available(zlib brotli zstd)
add_library(zlib_reference STATIC
    ${zlib_SOURCE_DIR}/adler32.c ${zlib_SOURCE_DIR}/compress.c ${zlib_SOURCE_DIR}/crc32.c ${zlib_SOURCE_DIR}/deflate.c
    ${zlib_SOURCE_DIR}/infback.c ${zlib_SOURCE_DIR}/inffast.c ${zlib_SOURCE_DIR}/inflate.c
    ${zlib_SOURCE_DIR}/inftrees.c ${zlib_SOURCE_DIR}/trees.c ${zlib_SOURCE_DIR}/uncompr.c ${zlib_SOURCE_DIR}/zutil.c)
target_include_directories(zlib_reference SYSTEM PUBLIC ${zlib_SOURCE_DIR})
file(GLOB brotli_sources ${brotli_SOURCE_DIR}/c/common/*.c ${brotli_SOURCE_DIR}/c/dec/*.c ${brotli_SOURCE_DIR}/c/enc/*.c)
add_library(brotli_reference STATIC ${brotli_sources})
target_include_directories(brotli_reference SYSTEM PUBLIC ${brotli_SOURCE_DIR}/c/include)
file(GLOB zstd_sources ${zstd_SOURCE_DIR}/lib/common/*.c ${zstd_SOURCE_DIR}/lib/compress/*.c
                       ${zstd_SOURCE_DIR}/lib/decompress/*.c)
add_library(zstd_reference STATIC ${zstd_sources})
target_include_directories(zstd_reference SYSTEM PUBLIC ${zstd_SOURCE_DIR}/lib)
target_compile_definitions(zstd_reference PRIVATE ZSTD_DISABLE_ASM)
compare_third_party(zlib_reference brotli_reference zstd_reference)

# Speed: what decoding and encoding cost in each engine, and the stream cache that Prax's benchmark decodes.
compare_program(compress_compare compress_compare.cpp)
target_link_libraries(compress_compare PRIVATE prax::compress prax::compress_select zlib_reference brotli_reference
                                               zstd_reference)
# zlib's input is const, as its streams only read it.
target_compile_definitions(compress_compare PRIVATE ZLIB_CONST)
if (APPLE)
    target_link_libraries(compress_compare PRIVATE compression)
endif()

# Agreement: lib/zstd beside the reference library, both ways.
compare_program(zstd_agreement zstd_agreement.cpp)
target_link_libraries(zstd_agreement PRIVATE prax::zstd prax::core_cpp zstd_reference)
