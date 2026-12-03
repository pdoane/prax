# Applies the patches of a directory, in the order of their names, to a fetched source tree. pr_patch_arguments
# (dependencies.cmake) runs it as a dependency's patch step, in CMake's script mode with the tree as the working
# directory:
#
#   cmake -DGIT=<git> -DCEILING=<directory> -DDIRECTORY=<directory of patches> -P pr_patch.cmake
#
# A tree that already holds the patches is left as it is: FetchContent runs the step again on a tree that it patched,
# as after an upgrade of CMake, and the patches would not apply twice. Git runs with CEILING as its ceiling, outside the
# repository that holds the build directory, which `git apply` would otherwise patch instead.

file(GLOB patches ${DIRECTORY}/*.patch)
list(SORT patches)
set(ENV{GIT_CEILING_DIRECTORIES} "${CEILING}")
set(reversed ${patches})
list(REVERSE reversed)
execute_process(COMMAND "${GIT}" apply --reverse --check ${reversed} RESULT_VARIABLE applied OUTPUT_QUIET ERROR_QUIET)
if (applied EQUAL 0)
    return()
endif()
execute_process(COMMAND "${GIT}" apply ${patches} COMMAND_ERROR_IS_FATAL ANY)
