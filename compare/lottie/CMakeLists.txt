# rlottie, a Lottie player, which draws the references of Prax's rlottie suite (tools/suite/reftest.py), and
# which the build of this project alone compiles.
# A static library of the player alone. Its build predates CMake's current policies: it installs to /usr/lib unless
# told otherwise, an absolute path that CMake refuses on Windows, and it enables ASM but assembles nothing here.
# CMP0194's old behavior accepts cl as the assembler, so the build does not pick up a gcc from the path.
# Its NEON drawing needs 32-bit ARM assembly, so an arm64 build draws without it. Its warnings are its own.
block(SCOPE_FOR VARIABLES)
    set(CMAKE_POLICY_VERSION_MINIMUM 3.10)
    set(LIB_INSTALL_DIR lib)
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    set(CMAKE_POLICY_DEFAULT_CMP0194 OLD)
    set(BUILD_SHARED_LIBS OFF)
    set(LOTTIE_MODULE OFF)
    set(LOTTIE_THREAD OFF)
    pr_dependency_available(rlottie)
endblock()
compare_third_party(rlottie)
# It builds without exceptions, so MSVC's standard library is told not to use them, or its headers warn (C4530)
# despite /w.
if (MSVC)
    target_compile_definitions(rlottie PRIVATE _HAS_EXCEPTIONS=0)
endif()
if (CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
    target_compile_options(rlottie PRIVATE -U__ARM_NEON__)
endif()
# Its check for undefined symbols is meant for its shared library. The linker now warns about it in whatever links
# the static library.
get_target_property(PR_RLOTTIE_LINKS rlottie INTERFACE_LINK_LIBRARIES)
list(FILTER PR_RLOTTIE_LINKS EXCLUDE REGEX "undefined")
set_target_properties(rlottie PROPERTIES INTERFACE_LINK_LIBRARIES "${PR_RLOTTIE_LINKS}")

# The references of the rlottie suite, which rlottie draws.
compare_program(rlottie_reference rlottie_reference.cpp)
target_link_libraries(rlottie_reference PRIVATE rlottie::rlottie compare_png)
