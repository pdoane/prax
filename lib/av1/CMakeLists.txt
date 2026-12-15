# AV1: the pictures of the frames that a bitstream codes without reference to other frames, as AVIF's still images
# code them, and the syntax of every frame, for decoders that decode its tiles themselves.
pr_library(av1 INCLUDE include
    src/av1.cpp
    src/av1_bits.cpp
    src/av1_cdef.cpp
    src/av1_cdf.cpp
    src/av1_decoder.cpp
    src/av1_film_grain.cpp
    src/av1_frame.cpp
    src/av1_frame_header.cpp
    src/av1_frame_state.cpp
    src/av1_intra.cpp
    src/av1_loop_filter.cpp
    src/av1_obu.cpp
    src/av1_reconstruct.cpp
    src/av1_restoration.cpp
    src/av1_sequence.cpp
    src/av1_superres.cpp
    src/av1_symbol.cpp
    src/av1_tile_decoder.cpp
    src/av1_tile_group.cpp
    src/av1_transform.cpp
    src/av1_walk.cpp
    src/av1_warp.cpp
    GENERATED av1
    src/av1_tables.cpp
)
target_link_libraries(pr_av1 PUBLIC prax::core PRIVATE prax::core_cpp prax::simd_cpp)

if (PR_DEVELOP)
    pr_module_tests(av1
        tests/test_av1.cpp
        tests/test_av1_filters.cpp
        tests/test_av1_headers.cpp
        tests/test_av1_parser.cpp
        tests/test_av1_headers.cpp
        tests/test_av1_parser.cpp
        tests/test_av1_reconstruct.cpp
        tests/test_av1_c.c
    )
    # The tests read the decoder's internal headers, whose kernels inline lib/simd's vectors.
    target_link_libraries(av1_tests PRIVATE prax::simd_cpp)
    # Streams of inter frames that SVT-AV1 encoded (tests/test_av1_headers.cpp, tests/test_av1_parser.cpp).
    target_link_libraries(av1_tests PRIVATE harness_resources prax::resource)
    pr_resources(av1_tests
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/ra.obu@av1/ra.obu
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/ld.obu@av1/ld.obu
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/zoom.obu@av1/zoom.obu
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/rotate.obu@av1/rotate.obu)
    pr_module_stress(av1 tests/stress_av1.cpp)
endif()
