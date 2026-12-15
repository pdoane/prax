# JBIG2 (T.88): bilevel pages of generic, refinement, text and halftone regions, in JBIG2 files and embedded as PDF's
# JBIG2Decode filter carries them.
pr_library(jbig2 INCLUDE include
    src/jbig2.cpp
    src/jbig2_bitmap.cpp
    src/jbig2_generic.cpp
    src/jbig2_halftone.cpp
    src/jbig2_huffman.cpp
    src/jbig2_text.cpp
)
target_link_libraries(pr_jbig2 PUBLIC prax::core PRIVATE prax::core_cpp prax::coding prax::ccitt)

if (PR_DEVELOP)
    pr_module_tests(jbig2
        tests/test_jbig2.cpp
        tests/test_jbig2_c.c
    )
endif()
