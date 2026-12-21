# The backends of a module, and its selector.
#
# A module declares each of its backends, and each unit of sources that several backends share. Each is a separate
# library that links the module. The module never links its backends, so a backend may build on any library that
# builds on the module. A backend builds if its option PR_<MODULE>_<BACKEND> is on (pr_backend_option) and every
# variable in its WHEN list is true. A shared unit builds with the first backend that uses it. The module's selector
# (pr_select) links every backend that builds, and gets a PR_<MODULE>_HAS_<BACKEND> definition for each.
#
#   pr_backend_shared(<module> <unit> [SOURCES <source>...] [INCLUDE <directory>] [LINK <target>...])
#   pr_backend(<module> <backend> [UNSELECTED] [SOURCES <source>...] [INCLUDE <directory>] [SHARED <unit>...]
#       [WHEN <variable>...] [LINK <target>...])
#   pr_select(<module> [FIXED] [SOURCES <source>...] [INCLUDE <directory>] [LINK <target>...])
#
# A backend's library is pr_<module>_<backend>, linked as prax::<module>_<backend>. A shared unit's library is
# pr_<module>_<unit>, named so that it cannot be mistaken for a backend. A backend links its module, whose backend
# header it implements, and its shared units. LINK lists the library's other dependencies, linked privately unless
# preceded by PUBLIC; a shared unit's LINK lists all of its dependencies. A backend never links another backend: it
# uses other modules through their interfaces, and receives their objects from its caller. An UNSELECTED backend is
# one that only a program creates, through the backend's own constructor, typically because it needs something that
# only the program can provide; the selector neither offers nor links it.
#
# A module's CMakeLists.txt can add to a backend's library when the backend builds, by testing
# `if (TARGET pr_<module>_<backend>)`.

# Declares a unit of sources shared by `module`'s backends. The first backend that uses the unit creates its library.
function(pr_backend_shared module unit)
    cmake_parse_arguments(PARSE_ARGV 2 SHARED "" "INCLUDE" "SOURCES;LINK")
    string(TOUPPER "${module}_${unit}" key)
    set(sources)
    foreach(source IN LISTS SHARED_SOURCES)
        cmake_path(ABSOLUTE_PATH source NORMALIZE)
        list(APPEND sources ${source})
    endforeach()
    set(include)
    if (SHARED_INCLUDE)
        set(include ${SHARED_INCLUDE})
        cmake_path(ABSOLUTE_PATH include NORMALIZE)
    endif()
    set_property(GLOBAL PROPERTY PR_SHARED_SOURCES_${key} "${sources}")
    set_property(GLOBAL PROPERTY PR_SHARED_INCLUDE_${key} "${include}")
    set_property(GLOBAL PROPERTY PR_SHARED_LINK_${key} "${SHARED_LINK}")
    set_property(GLOBAL APPEND PROPERTY PR_SHARED_UNITS ${key})
endfunction()

# Creates the library of `module`'s shared unit, unless an earlier backend already created it.
function(pr_backend_shared_library module unit)
    string(TOUPPER "${module}_${unit}" key)
    get_property(units GLOBAL PROPERTY PR_SHARED_UNITS)
    if (NOT key IN_LIST units)
        message(FATAL_ERROR "${module}: no shared unit ${unit} (pr_backend_shared)")
    endif()
    if (TARGET pr_${module}_${unit})
        return()
    endif()
    get_property(sources GLOBAL PROPERTY PR_SHARED_SOURCES_${key})
    get_property(include GLOBAL PROPERTY PR_SHARED_INCLUDE_${key})
    get_property(linked GLOBAL PROPERTY PR_SHARED_LINK_${key})
    if (include)
        pr_library(${module}_${unit} INCLUDE ${include} ${sources})
    else()
        pr_library(${module}_${unit} ${sources})
    endif()
    target_link_libraries(pr_${module}_${unit} PRIVATE prax::core_cpp ${linked})
endfunction()

# Declares a backend of `module`. Its library builds if its option is on and every variable in WHEN is true.
function(pr_backend module backend)
    cmake_parse_arguments(PARSE_ARGV 2 BACKEND "UNSELECTED" "INCLUDE" "SOURCES;SHARED;WHEN;LINK")
    string(TOUPPER "${module}" MODULE)
    string(TOUPPER "${backend}" BACKEND)
    set(option PR_${MODULE}_${BACKEND})
    if (NOT DEFINED ${option})
        message(FATAL_ERROR "pr_backend(${module} ${backend}): ${option} is not declared (pr_backend_option)")
    endif()
    if (NOT ${option})
        return()
    endif()
    foreach(condition IN LISTS BACKEND_WHEN)
        if (NOT ${condition})
            return()
        endif()
    endforeach()
    set(target pr_${module}_${backend})
    if (BACKEND_INCLUDE)
        pr_library(${module}_${backend} INCLUDE ${BACKEND_INCLUDE} ${BACKEND_SOURCES})
    else()
        pr_library(${module}_${backend} ${BACKEND_SOURCES})
    endif()
    get_target_property(type ${target} TYPE)
    set(scope PRIVATE)
    if (type STREQUAL "INTERFACE_LIBRARY")
        set(scope INTERFACE)
    endif()
    target_link_libraries(${target} PUBLIC prax::${module})
    if (scope STREQUAL "PRIVATE")
        target_link_libraries(${target} PRIVATE prax::core_cpp)
    endif()
    foreach(unit IN LISTS BACKEND_SHARED)
        pr_backend_shared_library(${module} ${unit})
        target_link_libraries(${target} ${scope} prax::${module}_${unit})
    endforeach()
    if (BACKEND_LINK)
        target_link_libraries(${target} ${scope} ${BACKEND_LINK})
    endif()
    if (NOT BACKEND_UNSELECTED)
        set_property(GLOBAL APPEND PROPERTY PR_BACKENDS_BUILT_${MODULE} ${BACKEND})
        set_property(GLOBAL APPEND PROPERTY PR_BACKEND_TARGETS_${MODULE} prax::${module}_${backend})
    endif()
endfunction()

# Adds `module`'s selector library, prax::<module>_select. It links the module, lib/backend, and every backend that
# builds and is not UNSELECTED, and gets the module's PR_<MODULE>_HAS_<BACKEND> definitions. A FIXED selector creates
# what its arguments determine and never what the environment chooses, such as lib/syntax's registry of every language
# or lib/draw's renderer for a device, so it does not link lib/backend. Call it after the module declares its backends.
function(pr_select module)
    cmake_parse_arguments(PARSE_ARGV 1 SELECT "FIXED" "INCLUDE" "SOURCES;LINK")
    string(TOUPPER "${module}" MODULE)
    pr_library(${module}_select INCLUDE ${SELECT_INCLUDE} ${SELECT_SOURCES})
    get_property(backends GLOBAL PROPERTY PR_BACKEND_TARGETS_${MODULE})
    set(choice prax::backend)
    if (SELECT_FIXED)
        set(choice "")
    endif()
    target_link_libraries(pr_${module}_select PUBLIC prax::${module} ${choice} ${backends} ${SELECT_LINK}
        PRIVATE prax::core_cpp)
    get_property(built GLOBAL PROPERTY PR_BACKENDS_BUILT_${MODULE})
    foreach(backend IN LISTS built)
        target_compile_definitions(pr_${module}_select PRIVATE PR_${MODULE}_HAS_${backend})
    endforeach()
endfunction()
