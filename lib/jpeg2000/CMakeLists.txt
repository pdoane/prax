# JPEG 2000 (T.800, T.801): wavelet-coded images, as codestreams and in JP2 and JPX files, as PDF's JPXDecode filter
# carries them.
pr_library(jpeg2000 INCLUDE include
    src/jpeg2000.cpp
    src/jpeg2000_block.cpp
    src/jpeg2000_codestream.cpp
    src/jpeg2000_file.cpp
    src/jpeg2000_tile.cpp
    src/jpeg2000_wavelet.cpp
)
target_link_libraries(pr_jpeg2000 PUBLIC prax::core PRIVATE prax::core_cpp prax::coding prax::isobmff)

if (PR_DEVELOP)
    pr_module_tests(jpeg2000
        tests/test_jpeg2000.cpp
        tests/test_jpeg2000_c.c
    )
endif()
