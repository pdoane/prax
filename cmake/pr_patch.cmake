# Applies a directory of patches to a fetched dependency (pr_patch_arguments), for Prax's build and for the comparisons
# (compare/), which include this file.

# The directory of this file, which holds apply_patches.cmake.
set(_pr_patch_dir ${CMAKE_CURRENT_LIST_DIR})

# The FetchContent arguments that apply the patches in `directory` to the fetched source tree of the dependency `name`.
# A tree holds one set of patches, and git apply cannot apply a set to a tree that holds another. So the tree's directory
# is named for the patches' hash, and any change to the patches, in either direction, extracts a new tree. Adding or
# editing a patch configures the build again. The command runs Git outside the repository that holds the build directory,
# which `git apply` would otherwise patch instead.
function(pr_patch_arguments variable name directory)
    file(GLOB patches CONFIGURE_DEPENDS ${directory}/*.patch)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${patches})
    set(contents "")
    foreach (patch IN LISTS patches)
        file(READ ${patch} text)
        string(APPEND contents "${text}")
    endforeach()
    string(SHA256 hash "${contents}")
    string(SUBSTRING ${hash} 0 12 hash)
    # The trees of other patches are out of date, and extracting one again is cheap.
    file(GLOB trees ${FETCHCONTENT_BASE_DIR}/${name}-src ${FETCHCONTENT_BASE_DIR}/${name}-src-*)
    list(REMOVE_ITEM trees ${FETCHCONTENT_BASE_DIR}/${name}-src-${hash})
    if (trees)
        file(REMOVE_RECURSE ${trees})
    endif()
    find_package(Git REQUIRED)
    set(${variable} SOURCE_DIR ${FETCHCONTENT_BASE_DIR}/${name}-src-${hash}
        PATCH_COMMAND ${CMAKE_COMMAND} -DGIT=${GIT_EXECUTABLE} -DDIRECTORY=${directory}
        -DCEILING=${FETCHCONTENT_BASE_DIR} -P ${_pr_patch_dir}/apply_patches.cmake PARENT_SCOPE)
endfunction()
