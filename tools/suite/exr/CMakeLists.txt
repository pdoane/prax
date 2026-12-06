# The exr suite's harness (tools/suite/exr.py) and the exr benchmark's: lib/exr's decoder over files, each decoded as
# the samples of every channel of every level of every part (exr_image.h).
pr_harness(exr_check prax::exr exr_check.cpp exr_image.cpp)
target_link_libraries(exr_check PRIVATE harness_codecs prax::core_cpp)
