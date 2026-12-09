# Applies the patches of DIRECTORY (*.patch, in name order) to the dependency's tree in the working directory with Git
# at GIT, as its patch step (pr_patch_arguments), once. The patches are a series: each applies to the tree that the ones
# before it made, so a later patch may change what an earlier one added. CMake runs the step again over the tree that it
# patched when its record of the steps is out of date, as after an upgrade of CMake, so the step leaves a marker in the
# tree that it patched, and a tree with the marker is left as it is. Git looks for no repository above CEILING, so that
# the tree is patched as plain files.
#
# cmake -DGIT=<git> -DDIRECTORY=<patches> -DCEILING=<directory> -P apply_patches.cmake

cmake_minimum_required(VERSION 3.28)

set(marker .prax-patched)
file(GLOB patches ${DIRECTORY}/*.patch)
list(SORT patches)
set(ENV{GIT_CEILING_DIRECTORIES} ${CEILING})
if (EXISTS ${marker})
    return()
endif()

# Applies `series` to the tree at `tree` one patch at a time, in order, with `options` (such as --reverse), and sets
# `result` to whether every patch applied. A patch that does not apply leaves the tree as the patches before it made it.
function(apply_series tree series options result)
    foreach (patch IN LISTS series)
        execute_process(COMMAND ${GIT} apply ${options} ${patch} WORKING_DIRECTORY ${tree} RESULT_VARIABLE status
            OUTPUT_QUIET ERROR_QUIET)
        if (NOT status EQUAL 0)
            set(${result} FALSE PARENT_SCOPE)
            return()
        endif()
    endforeach()
    set(${result} TRUE PARENT_SCOPE)
endfunction()

# The series is tried on a copy of the tree, so that a tree it does not apply to is left as it is. A tree that a step
# patched before it left markers holds the patches already if they come off the copy, the last first.
get_filename_component(tree . ABSOLUTE)
get_filename_component(name ${tree} NAME)
set(scratch ${CEILING}/${name}-check)
file(REMOVE_RECURSE ${scratch})
file(COPY ${tree}/ DESTINATION ${scratch})
apply_series(${scratch} "${patches}" "" applies)
if (NOT applies)
    file(REMOVE_RECURSE ${scratch})
    file(COPY ${tree}/ DESTINATION ${scratch})
    set(reversed ${patches})
    list(REVERSE reversed)
    apply_series(${scratch} "${reversed}" --reverse applied)
endif()
file(REMOVE_RECURSE ${scratch})
if (applies)
    apply_series(${tree} "${patches}" "" patched)
    if (NOT patched)
        message(FATAL_ERROR "The patches of ${DIRECTORY} applied to a copy of ${tree} but not to the tree.")
    endif()
elseif (NOT applied)
    message(FATAL_ERROR "The patches of ${DIRECTORY} neither apply to ${tree} nor are applied to it. Remove the tree "
        "to fetch it again.")
endif()
file(TOUCH ${marker})
