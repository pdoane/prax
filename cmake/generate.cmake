# The tables that tools/gen's generators write, which the build compiles from its own tree, PR_GENERATED, where the
# libraries include them by their paths under lib, as their sources are. Each generator is a target, pr_generate_NAME,
# whose step runs tools/gen/generate.py: it copies the generator's tables in from the cache of its runs, which every
# worktree shares, or runs it, and fails if a public header that the repository holds differs from what it writes.

find_package(Python3 REQUIRED COMPONENTS Interpreter)

set(PR_GENERATED ${PROJECT_BINARY_DIR}/generated)

# Each generator's tables and public headers, as paths under the repository (PR_GENERATED_NAME and
# PR_GENERATED_PUBLIC_NAME), which configuring reads again when the generators' list changes.
execute_process(COMMAND ${Python3_EXECUTABLE} -m tools.gen.generate cmake ${PR_GENERATED}/generators.cmake
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR} COMMAND_ERROR_IS_FATAL ANY)
include(${PR_GENERATED}/generators.cmake)
set_property(DIRECTORY ${PROJECT_SOURCE_DIR} APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    ${PROJECT_SOURCE_DIR}/tools/gen/generate.py)

# What a generator's step reads: the tools' code and the data beside the generators, which the step narrows to what
# each generator's run depends on, and the checkouts' pins.
file(GLOB_RECURSE pr_generator_code CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/tools/*.py
    ${PROJECT_SOURCE_DIR}/tools/gen/*.txt)

# Defines the target of a generator, whose run takes the arguments after its name.
function(pr_generator name)
    set(tables)
    foreach (path IN LISTS PR_GENERATED_${name})
        list(APPEND tables ${PR_GENERATED}/${path})
    endforeach()
    set(public)
    foreach (path IN LISTS PR_GENERATED_PUBLIC_${name})
        list(APPEND public ${PROJECT_SOURCE_DIR}/${path})
    endforeach()
    set(stamp ${PR_GENERATED}/stamps/${name})
    add_custom_command(OUTPUT ${stamp}
        BYPRODUCTS ${tables}
        COMMAND ${Python3_EXECUTABLE} -m tools.gen.generate build ${name} --stamp ${stamp} --out ${PR_GENERATED} ${ARGN}
        DEPENDS ${pr_generator_code} ${public}
        WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
        COMMENT "Generating ${name}"
        VERBATIM)
    add_custom_target(pr_generate_${name} DEPENDS ${stamp})
endfunction()

# Adds a generator's tables to `target`, by their paths under the directory of the CMakeLists.txt that calls it, and
# makes the target's sources wait for them. A target whose sources include a generator's headers and none of its
# sources names the generator alone.
function(pr_generated target name)
    file(RELATIVE_PATH directory ${PROJECT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR})
    foreach (path IN LISTS ARGN)
        list(FIND PR_GENERATED_${name} ${directory}/${path} found)
        if (found EQUAL -1)
            message(FATAL_ERROR "gen_${name} writes no ${directory}/${path} (tools/gen/generate.py)")
        endif()
        target_sources(${target} PRIVATE ${PR_GENERATED}/${directory}/${path})
    endforeach()
    add_dependencies(${target} pr_generate_${name})
endfunction()

# The generators' runs, each with its arguments: lib/intl's data and lib/text's hyphenation rules for the languages
# that the build keeps, or every language's by default.
list(JOIN PR_INTL_LANGUAGES "," pr_intl_languages)
list(JOIN PR_TEXT_HYPHEN_LANGUAGES "," pr_text_hyphen_languages)
foreach (name IN LISTS PR_GENERATORS)
    if (name STREQUAL "intl" AND pr_intl_languages)
        pr_generator(intl "--languages=${pr_intl_languages}")
    elseif (name STREQUAL "hyphen" AND pr_text_hyphen_languages)
        pr_generator(hyphen "--languages=${pr_text_hyphen_languages}")
    else()
        pr_generator(${name})
    endif()
endforeach()
