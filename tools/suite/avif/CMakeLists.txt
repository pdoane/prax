# The avif suite's harness (tools/suite/avif.py): lib/image's AVIF codec over AVIF files (avif_image.h).
pr_harness(avif_check prax::image avif_check.cpp avif_image.cpp)
target_link_libraries(avif_check PRIVATE prax::image_builtin prax::core_cpp prax::file harness_files)
