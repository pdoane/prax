# Applies the patches of DIRECTORY (*.patch, in name order) to the dependency's tree in the working directory with Git
# at GIT, as its patch step (pr_patch_arguments), once. CMake runs the step again over the tree that it patched when its
# record of the steps is out of date, as after an upgrade of CMake, so the step leaves a marker in the tree that it
# patched, and a tree with the marker is left as it is. Git looks for no repository above CEILING, so that the tree is
# patched as plain files.
#
# cmake -DGIT=<git> -DDIRECTORY=<patches> -DCEILING=<directory> -P apply_patches.cmake

set(marker .prax-patched)
file(GLOB patches ${DIRECTORY}/*.patch)
list(SORT patches)
set(ENV{GIT_CEILING_DIRECTORIES} ${CEILING})
if (EXISTS ${marker})
    return()
endif()
execute_process(COMMAND ${GIT} apply --check ${patches} RESULT_VARIABLE applies OUTPUT_QUIET ERROR_QUIET)
if (applies EQUAL 0)
    execute_process(COMMAND ${GIT} apply ${patches} COMMAND_ERROR_IS_FATAL ANY)
    file(TOUCH ${marker})
    return()
endif()

# A tree that a step patched before it left markers holds the patches already if they come off it, one at a time and
# the last first, as the series must where two of its patches touch one file. They come off a copy of the tree, which
# is left as it is.
get_filename_component(tree . ABSOLUTE)
get_filename_component(name ${tree} NAME)
set(scratch ${CEILING}/${name}-check)
file(REMOVE_RECURSE ${scratch})
file(COPY ${tree}/ DESTINATION ${scratch})
set(reversed ${patches})
list(REVERSE reversed)
set(applied TRUE)
foreach (patch IN LISTS reversed)
    execute_process(COMMAND ${GIT} apply --reverse ${patch} WORKING_DIRECTORY ${scratch} RESULT_VARIABLE removed
        OUTPUT_QUIET ERROR_QUIET)
    if (NOT removed EQUAL 0)
        set(applied FALSE)
        break()
    endif()
endforeach()
file(REMOVE_RECURSE ${scratch})
if (NOT applied)
    message(FATAL_ERROR "The patches of ${DIRECTORY} neither apply to ${tree} nor are applied to it. Remove the tree "
        "to fetch it again.")
endif()
file(TOUCH ${marker})
