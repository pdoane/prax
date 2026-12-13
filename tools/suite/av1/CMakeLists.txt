# The av1 suite's harness (tools/suite/av1.py): lib/av1's decoder over the AV1 images of AVIF files and the frames of AV1
# test vectors (av1_case.h).
pr_harness(av1_check prax::av1 av1_check.cpp av1_case.cpp)
target_link_libraries(av1_check PRIVATE prax::heif prax::core_cpp prax::file harness_files)
