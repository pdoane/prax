# The jpeg2000 suite's harness (tools/suite/jpeg2000.py) and the jpeg2000 benchmark's: lib/jpeg2000's decoder over
# codestreams and files, beside the images that they decode to.
pr_harness(jpeg2000_check prax::jpeg2000 jpeg2000_check.cpp)
target_link_libraries(jpeg2000_check PRIVATE harness_codecs prax::color prax::core_cpp)
