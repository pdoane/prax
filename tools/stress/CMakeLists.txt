# The harnesses of the stress tests (tools/stress/registry.py), which ./dev.sh stress runs.

# Decoders given their inputs damaged: the fixtures of their libraries, and the test fonts.
pr_harness(decoder_stress prax::zstd decoder_stress.cpp)
target_include_directories(decoder_stress PRIVATE ${PROJECT_SOURCE_DIR}/lib)
target_link_libraries(decoder_stress PRIVATE prax::brotli prax::lzfse prax::webp prax::font prax::core_cpp)
target_link_libraries(decoder_stress PRIVATE prax::file harness_files)
target_compile_definitions(decoder_stress PRIVATE PR_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
                                                  PR_TEST_FONTS_DIR="${PR_TEST_FONTS_DIR}")

# The path library's fills and combinations over random shapes.
pr_harness(path_stress prax::path path_stress.cpp)
target_link_libraries(path_stress PRIVATE prax::core_cpp)
