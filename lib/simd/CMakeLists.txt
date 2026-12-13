# SIMD: vectors of lanes over each instruction set's intrinsics, for the kernels of the implementations. It is a C++ layer
# alone, and header-only, so that its operations inline into the kernels.
pr_library(simd_cpp INCLUDE cpp/include)
target_link_libraries(pr_simd_cpp INTERFACE prax::core prax::core_cpp)

if (PR_DEVELOP)
    pr_module_tests(simd_cpp
        cpp/tests/test_simd.cpp
    )
endif()
