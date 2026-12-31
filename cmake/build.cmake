# The functions that the build's CMakeLists.txt files declare targets with.

# One warning set for every target of the engine. Under MSVC, some warnings are off because they fire on the C API's
# design: a C function returning a record that has C++ constructors under __cplusplus (C4190), a record's anonymous
# union or struct (C4201), and a record that ends in a flexible array (C4200). Others are off because the other
# compilers' warnings below check the same code more precisely: conversions and comparisons between integer types
# (C4244, C4245, C4267, C4018, C4389), which MSVC reports where a closed set's enum constant converts to the set's
# integer type; shadowing (C4456, C4457, C4458); and the flow analysis that guesses at uninitialized variables and
# unreachable code (C4701, C4703, C4702). Negating an unsigned value (C4146), truncating a constant in a cast (C4310),
# adding constants of different enums (C5054), an array rvalue decaying in C (C4223), and padding a structure to the
# alignment that a field requests (C4324) are deliberate.
#
# A development build makes every warning an error, the linker's too. A build that includes Prax as a dependency keeps
# the warnings, because a newer compiler's new warnings must not break a consumer's build.
#
# clang-cl takes Clang's warnings, but reads -Wall as MSVC's /Wall, every warning there is, so it takes Clang's own
# -Wall through /clang:.
if (CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC" AND NOT MSVC_VERSION STREQUAL "" AND
        CMAKE_C_COMPILER_ID STREQUAL "Clang")
    set(_pr_wall /clang:-Wall)
else()
    set(_pr_wall -Wall)
endif()
# Clang is the compiler whose warnings the code answers to. MSVC and GCC leave out those that they give where Clang, which
# knows more of a value, does not: of conversions, signs, shadowed names, variables that may be uninitialized, and
# indices that may be out of bounds. GCC also warns of the direction marks that the locales' data holds, and of a vector
# type of x86's intrinsics that is a template argument, whose attributes it drops.
set(_pr_gnu_warnings -Wall -Wimplicit-fallthrough -Wcast-qual -Wundef -Wdouble-promotion -Wformat=2
    -Wno-sign-compare -Wno-maybe-uninitialized -Wno-bidi-chars -Wno-unused-result
    -Wno-array-bounds -Wno-stringop-overflow -Wno-ignored-attributes)
add_library(pr_warnings INTERFACE)
target_compile_options(pr_warnings INTERFACE
    $<$<C_COMPILER_ID:MSVC>:/W4 /wd4190 /wd4201 /wd4200 /wd4244 /wd4245 /wd4267 /wd4018 /wd4389 /wd4456 /wd4457
        /wd4458 /wd4701 /wd4703 /wd4702 /wd4146 /wd4310 /wd5054 /wd4223 /wd4324>
    $<$<COMPILE_LANG_AND_ID:C,GNU>:${_pr_gnu_warnings}>
    $<$<COMPILE_LANG_AND_ID:CXX,GNU>:${_pr_gnu_warnings}>
    $<$<AND:$<NOT:$<C_COMPILER_ID:MSVC,GNU>>,$<COMPILE_LANGUAGE:C,CXX,OBJCXX>>:${_pr_wall} -Wshadow -Wconversion
        -Wsign-conversion -Wimplicit-fallthrough -Wcast-align -Wcast-qual -Wundef -Wdouble-promotion
        -Wmissing-prototypes -Wunreachable-code -Wformat=2 -Wunused-parameter>
    $<$<COMPILE_LANG_AND_ID:CXX,Clang,AppleClang>:-Wzero-as-null-pointer-constant>
    $<$<COMPILE_LANG_AND_ID:CXX,Clang,AppleClang>:-Wnullability-completeness -Wcomma -Wextra-semi>
    $<$<COMPILE_LANG_AND_ID:C,Clang,AppleClang>:-Wnullability-completeness -Wcomma>
)
if (PR_DEVELOP)
    target_compile_options(pr_warnings INTERFACE $<$<C_COMPILER_ID:MSVC>:/WX>
        $<$<AND:$<NOT:$<C_COMPILER_ID:MSVC>>,$<COMPILE_LANGUAGE:C,CXX,OBJCXX>>:-Werror>)
    if (MSVC)
        target_link_options(pr_warnings INTERFACE /WX)
    elseif (APPLE)
        target_link_options(pr_warnings INTERFACE LINKER:-fatal_warnings)
    else()
        target_link_options(pr_warnings INTERFACE LINKER:--fatal-warnings)
    endif()
endif()

# Links the JavaScript library `file` (Emscripten's --js-library) into every program that links the library `target`,
# from the source tree in a build and from the package once installed.
#
#   pr_js_library(<target> <file>)
function(pr_js_library target file)
    get_filename_component(name ${file} NAME)
    set(source ${CMAKE_CURRENT_SOURCE_DIR}/${file})
    target_link_options(${target} INTERFACE
        "SHELL:--js-library $<BUILD_INTERFACE:${source}>$<INSTALL_INTERFACE:$<INSTALL_PREFIX>/${CMAKE_INSTALL_DATADIR}/prax/${name}>")
    set_property(TARGET ${target} APPEND PROPERTY INTERFACE_LINK_DEPENDS $<BUILD_INTERFACE:${source}>)
    if (PR_INSTALL)
        install(FILES ${source} DESTINATION ${CMAKE_INSTALL_DATADIR}/prax)
    endif()
endfunction()

# Finds the system's libraries of pkg-config's `modules`, as the imported target PkgConfig::<name>, and records them for
# the installed package, which finds them again for its consumers (install.cmake).
#
#   pr_pkg_config(<name> <module>...)
function(pr_pkg_config name)
    if (TARGET PkgConfig::${name})
        return()
    endif()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(${name} REQUIRED IMPORTED_TARGET GLOBAL ${ARGN})
    list(JOIN ARGN " " modules)
    set_property(GLOBAL APPEND PROPERTY PR_PKG_CONFIG_PACKAGES "${name}=${modules}")
endfunction()

# Generates the client code of Wayland protocols, by their paths under wayland-protocols' directory, into `target`. An
# absolute path names a protocol that the repository carries, as one outside wayland-protocols. The headers are
# wayland-protocols/<name>-client-protocol.h, which the target includes privately, and the code is compiled with the
# target, without its warnings.
#
#   pr_wayland_protocols(<target> <protocol>...)
function(pr_wayland_protocols target)
    find_package(PkgConfig REQUIRED)
    find_program(PR_WAYLAND_SCANNER wayland-scanner REQUIRED)
    pkg_get_variable(protocols wayland-protocols pkgdatadir)
    if (NOT protocols)
        message(FATAL_ERROR "pr_wayland_protocols: wayland-protocols is not installed")
    endif()
    set(directory ${CMAKE_CURRENT_BINARY_DIR}/wayland_protocols/wayland-protocols)
    file(MAKE_DIRECTORY ${directory})
    foreach (protocol IN LISTS ARGN)
        get_filename_component(name ${protocol} NAME_WE)
        if (IS_ABSOLUTE ${protocol})
            set(xml ${protocol})
        else()
            set(xml ${protocols}/${protocol})
        endif()
        set(header ${directory}/${name}-client-protocol.h)
        set(code ${directory}/${name}-protocol.c)
        add_custom_command(OUTPUT ${header} ${code}
            COMMAND ${PR_WAYLAND_SCANNER} client-header ${xml} ${header}
            COMMAND ${PR_WAYLAND_SCANNER} private-code ${xml} ${code}
            DEPENDS ${xml}
            COMMENT "Generating the client code of ${name}")
        target_sources(${target} PRIVATE ${header} ${code})
        set_source_files_properties(${code} PROPERTIES COMPILE_OPTIONS "${PR_NO_WARNINGS}")
    endforeach()
    target_include_directories(${target} SYSTEM PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/wayland_protocols)
endfunction()

# Declares PR_<MODULE>_<BACKEND>, the option that builds a backend's library, prax::<module>_<backend>. It defaults to
# ON where `default` is true, and, in a development build or a build of the examples or apps, wherever `supported` is
# true.
#
#   pr_backend_option(<option> <doc> <default> <supported>)
function(pr_backend_option option doc default supported)
    if (default OR ((PR_DEVELOP OR PR_EXAMPLES OR PR_APPS) AND supported))
        option(${option} "${doc}" ON)
    else()
        option(${option} "${doc}" OFF)
    endif()
endfunction()

# Adds a library of the engine, `name`: the target pr_<name>, which other targets and consumers name as prax::<name>.
# INCLUDE names the directory whose pr/ holds the library's public headers, which are installed with it and included as
# "pr/<header>". GENERATED names a generator and the sources of the library that it writes (pr_generated). A library
# without sources is an INTERFACE library. Every library of the engine is installed and exported.
#
#   pr_library(<name> [INCLUDE <directory>] <source>... [GENERATED <generator> <source>...])
function(pr_library name)
    cmake_parse_arguments(PARSE_ARGV 1 LIBRARY "" "INCLUDE" "GENERATED")
    set(target pr_${name})
    if (LIBRARY_UNPARSED_ARGUMENTS OR LIBRARY_GENERATED)
        add_library(${target} STATIC ${LIBRARY_UNPARSED_ARGUMENTS})
        target_link_libraries(${target} PRIVATE $<BUILD_LOCAL_INTERFACE:pr_warnings>)
        set(scope PUBLIC)
    else()
        add_library(${target} INTERFACE)
        set(scope INTERFACE)
    endif()
    add_library(prax::${name} ALIAS ${target})
    set_target_properties(${target} PROPERTIES EXPORT_NAME ${name})
    if (LIBRARY_INCLUDE)
        pr_headers(${target} ${scope} ${LIBRARY_INCLUDE})
    endif()
    if (LIBRARY_GENERATED)
        pr_generated(${target} ${LIBRARY_GENERATED})
    endif()
    set_property(GLOBAL APPEND PROPERTY PR_LIBRARIES ${target})
endfunction()

# Adds the headers under `directory`'s pr/ to the target's public headers, which it installs.
function(pr_headers target scope directory)
    cmake_path(ABSOLUTE_PATH directory NORMALIZE)
    file(GLOB headers CONFIGURE_DEPENDS ${directory}/pr/*)
    target_sources(${target} ${scope} FILE_SET HEADERS BASE_DIRS ${directory} FILES ${headers})
endfunction()

# Builds third-party targets with their warnings off. Their warnings are their authors' to act on, and a compiler that
# warns about more than theirs did would otherwise break the build.
set(PR_NO_WARNINGS $<IF:$<C_COMPILER_ID:MSVC>,/w,-w>)
function(pr_third_party)
    foreach (target IN LISTS ARGN)
        set_target_properties(${target} PROPERTIES COMPILE_WARNING_AS_ERROR OFF)
        target_compile_options(${target} PRIVATE ${PR_NO_WARNINGS})
    endforeach()
endfunction()

# Builds third-party sources that a target of the engine compiles beside its own.
function(pr_third_party_sources)
    set_source_files_properties(${ARGN} PROPERTIES COMPILE_OPTIONS ${PR_NO_WARNINGS})
endfunction()

# Builds every target of the directory `dir`, and of its subdirectories, as third-party code.
function(pr_third_party_directory dir)
    get_property(targets DIRECTORY ${dir} PROPERTY BUILDSYSTEM_TARGETS)
    foreach (target IN LISTS targets)
        get_target_property(type ${target} TYPE)
        if (NOT type STREQUAL "INTERFACE_LIBRARY" AND NOT type STREQUAL "UTILITY")
            pr_third_party(${target})
        endif()
    endforeach()
    get_property(subdirectories DIRECTORY ${dir} PROPERTY SUBDIRECTORIES)
    foreach (subdirectory IN LISTS subdirectories)
        pr_third_party_directory(${subdirectory})
    endforeach()
endfunction()

# Gives every target that the build compiles or links in the directory `dir`, and in its subdirectories, the options
# that the whole build shares, the third-party targets included: PR_BUILD_COMPILE_OPTIONS,
# PR_BUILD_COMPILE_DEFINITIONS and PR_BUILD_LINK_OPTIONS, which hold what the platform or the build's programs require of
# every object and every link, such as the instruction set. They come before a target's own options, so that a target
# can override them. Called once every target exists.
function(pr_build_options dir)
    get_property(targets DIRECTORY ${dir} PROPERTY BUILDSYSTEM_TARGETS)
    foreach (target IN LISTS targets)
        get_target_property(type ${target} TYPE)
        if (NOT type STREQUAL "INTERFACE_LIBRARY" AND NOT type STREQUAL "UTILITY")
            target_compile_options(${target} BEFORE PRIVATE ${PR_BUILD_COMPILE_OPTIONS})
            target_compile_definitions(${target} PRIVATE ${PR_BUILD_COMPILE_DEFINITIONS})
            target_link_options(${target} BEFORE PRIVATE ${PR_BUILD_LINK_OPTIONS})
        endif()
    endforeach()
    get_property(subdirectories DIRECTORY ${dir} PROPERTY SUBDIRECTORIES)
    foreach (subdirectory IN LISTS subdirectories)
        pr_build_options(${subdirectory})
    endforeach()
endfunction()

# Shaders: Slang, compiled at build time into a shader library for each backend that the platform builds (Metal on Apple
# platforms, Direct3D 12 on Windows, and Vulkan where the build has it), by shader_library.cmake. `source` compiles into
# a header that holds the library's bytes as `const unsigned char <VARIABLE>[]`, which a source includes by the path of
# the shader's directory under lib, or under the root outside lib: "<module>/.../<VARIABLE>.h". A shader includes
# pr/gpu.slang, and INCLUDE names other directories that it includes from, and DEPENDS the files that it includes that
# the build generates. DEFINES names macros that the source is compiled with, each defined to 1, so that one source
# compiles into several libraries, each with a VARIABLE of its own.
#
# The command's output is a stamp it touches on every run, and the header is its byproduct, rewritten only when its
# bytes change: a source that includes the header recompiles only when the shader does, and a build tool that compares
# times (MSBuild), not only one that restats outputs (Ninja), sees the command as done once it has run, so a no-op
# rebuild compiles no shader.
#
# METAL_SOURCE keeps the library's Metal code as source, as PR_GPU_METAL_SHADER_SOURCE does for every library.
#
#   pr_slang(<target> <source> VARIABLE <name> [METAL_SOURCE] [INCLUDE <directory>...] [DEPENDS <file>...]
#            [DEFINES <macro>...])
function(pr_slang target source)
    cmake_parse_arguments(PARSE_ARGV 2 SLANG "METAL_SOURCE" "VARIABLE" "INCLUDE;DEPENDS;DEFINES")
    set(metal_source OFF)
    if (SLANG_METAL_SOURCE OR PR_GPU_METAL_SHADER_SOURCE)
        set(metal_source ON)
    endif()
    cmake_path(ABSOLUTE_PATH source NORMALIZE)
    cmake_path(RELATIVE_PATH source BASE_DIRECTORY ${PROJECT_SOURCE_DIR} OUTPUT_VARIABLE relative)
    cmake_path(GET relative PARENT_PATH directory)
    string(REGEX REPLACE "^lib/" "" directory "${directory}")
    set(header ${PROJECT_BINARY_DIR}/slang/${directory}/${SLANG_VARIABLE}.h)
    set(stamp ${PROJECT_BINARY_DIR}/slang/${directory}/${SLANG_VARIABLE}.stamp)
    list(JOIN PR_SHADER_TARGETS "|" targets)
    set(includes ${PROJECT_SOURCE_DIR}/lib/gpu/include ${SLANG_INCLUDE})
    list(JOIN includes "|" includes)
    list(JOIN SLANG_DEFINES "|" defines)
    add_custom_command(OUTPUT ${stamp}
        BYPRODUCTS ${header}
        COMMAND ${CMAKE_COMMAND} -DSLANGC=${PR_SLANGC} -DTARGETS=${targets} -DVARIABLE=${SLANG_VARIABLE}
            -DMETAL_SDK=${PR_METAL_SDK} -DMETAL_SOURCE=${metal_source} -DINCLUDES=${includes} -DDEFINES=${defines}
            -DSOURCE=${source}
            -DHEADER=${header} -DSTAMP=${stamp}
            -DDEPFILE=${stamp}.d
            -DSCRATCH=${PROJECT_BINARY_DIR}/slang/${directory}/${SLANG_VARIABLE} -DROOT=${PROJECT_SOURCE_DIR}
            -P ${PROJECT_SOURCE_DIR}/cmake/shader_library.cmake
        DEPENDS ${source} ${PROJECT_SOURCE_DIR}/cmake/shader_library.cmake
            ${PROJECT_SOURCE_DIR}/cmake/shader_reflect.cmake
            ${PROJECT_SOURCE_DIR}/lib/gpu/include/pr/gpu.slang ${SLANG_DEPENDS}
        DEPFILE ${stamp}.d
        COMMENT "Compiling ${relative}"
        VERBATIM)
    target_sources(${target} PRIVATE ${stamp} ${header})
    target_include_directories(${target} PRIVATE ${PROJECT_BINARY_DIR}/slang)
endfunction()

# Embeds files in a target's binary. FILES are paths under `directory`. Their contents go into a generated header, which
# a source of the target includes as "<path>/<VARIABLE>.h". The path is that of `directory` under lib, or under the root
# if `directory` is outside lib. The header defines two arrays of PrStringView in pr_impl, with one element per file in
# the order of FILES. <VARIABLE>Paths holds the paths under `directory`, and <VARIABLE>Bytes holds the contents. A
# change to one of the files reconfigures the build.
#
#   pr_embed(<target> <directory> VARIABLE <name> FILES <file>...)
function(pr_embed target directory)
    cmake_parse_arguments(PARSE_ARGV 2 EMBED "" "VARIABLE" "FILES")
    cmake_path(ABSOLUTE_PATH directory NORMALIZE)
    cmake_path(RELATIVE_PATH directory BASE_DIRECTORY ${PROJECT_SOURCE_DIR} OUTPUT_VARIABLE relative)
    string(REGEX REPLACE "^lib/" "" relative "${relative}")
    set(paths "")
    set(contents "")
    foreach (file IN LISTS EMBED_FILES)
        set(path ${directory}/${file})
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${path})
        file(READ ${path} hex HEX)
        file(SIZE ${path} size)
        # Each byte is a separate literal. Otherwise a hexadecimal escape would absorb the hex digits that follow it.
        string(REGEX REPLACE "([0-9a-f][0-9a-f])" "\\\\x\\1\"\"" bytes "${hex}")
        string(APPEND paths "    PrStringView{\"${file}\", sizeof(\"${file}\") - 1},\n")
        string(APPEND contents "    PrStringView{\"${bytes}\", ${size}},\n")
    endforeach()
    set(content "// Generated by pr_embed (cmake/build.cmake) from ${relative}. Do not edit.\n\n#pragma once\n\n")
    string(APPEND content "#include \"pr/string_view.h\"\n\nnamespace pr_impl {\n\n")
    string(APPEND content "constexpr PrStringView ${EMBED_VARIABLE}Paths[] = {\n${paths}};\n\n")
    string(APPEND content "constexpr PrStringView ${EMBED_VARIABLE}Bytes[] = {\n${contents}};\n\n} // namespace pr_impl\n")
    file(CONFIGURE OUTPUT ${PROJECT_BINARY_DIR}/embed/${relative}/${EMBED_VARIABLE}.h CONTENT "${content}" @ONLY)
    target_include_directories(${target} PRIVATE ${PROJECT_BINARY_DIR}/embed)
endfunction()

# Sets `out` to `text` as a JSON string.
function(pr_json_string out text)
    string(REPLACE "\\" "\\\\" text "${text}")
    string(REPLACE "\"" "\\\"" text "${text}")
    set(${out} "\"${text}\"" PARENT_SCOPE)
endfunction()

# Adds a test that ./dev.sh runs (tools/build/unit_tests.py), which the build lists in tests.json in its directory
# (pr_write_tests). COMMAND runs in WORKING_DIRECTORY, the current binary directory by default, with the ENVIRONMENT
# variables set, each as NAME=value. A command whose first word is a target runs the target's program, under the
# build's emulator if it has one. The test passes if the command exits 0 and, with PASS, prints a match of that regular
# expression. TIMEOUT, in seconds, ends a command that takes longer. A test of KIND doctest is a binary of doctest's
# cases, which takes doctest's options and times each case (tools/harness/test_main.cpp).
#
#   pr_add_test(<name> COMMAND <word>... [WORKING_DIRECTORY <directory>] [ENVIRONMENT <NAME=value>...]
#               [PASS <regex>] [TIMEOUT <seconds>] [KIND doctest])
function(pr_add_test name)
    cmake_parse_arguments(PARSE_ARGV 1 TEST "" "WORKING_DIRECTORY;PASS;TIMEOUT;KIND" "COMMAND;ENVIRONMENT")
    if (NOT TEST_WORKING_DIRECTORY)
        set(TEST_WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
    endif()
    if (NOT TEST_KIND)
        set(TEST_KIND command)
    endif()
    if (NOT TEST_TIMEOUT)
        set(TEST_TIMEOUT 0)
    endif()
    # The test is written once every target exists (pr_write_tests), since its command may name a target that a later
    # directory adds.
    set_property(GLOBAL APPEND PROPERTY PR_TESTS ${name})
    foreach (field COMMAND ENVIRONMENT WORKING_DIRECTORY PASS TIMEOUT KIND)
        set_property(GLOBAL PROPERTY PR_TEST_${name}_${field} "${TEST_${field}}")
    endforeach()
endfunction()

# Defines each NAME in the program `target` as the path that the program knows a directory by: one that it reads, or that
# it makes and writes. A program that runs on the host, or on a simulator, which reads the host's files, has the
# directory itself. A program for Android has the place on the device that its runner copies the directory to
# (tools/build/android.py), which tests.json lists for the test of the program's name.
#
#   pr_test_directories(<target> <NAME>=<directory>...)
function(pr_test_directories target)
    foreach (entry IN LISTS ARGN)
        string(FIND "${entry}" "=" equals)
        string(SUBSTRING "${entry}" 0 ${equals} name)
        math(EXPR start "${equals} + 1")
        string(SUBSTRING "${entry}" ${start} -1 directory)
        set(path "${directory}")
        if (PR_ANDROID)
            string(REPLACE "${PROJECT_BINARY_DIR}/" "/data/local/tmp/prax/build/" path "${path}")
            string(REPLACE "${PROJECT_SOURCE_DIR}/" "/data/local/tmp/prax/source/" path "${path}")
            set_property(GLOBAL APPEND PROPERTY PR_TEST_DIRECTORIES_${target} "${directory}=${path}")
        endif()
        target_compile_definitions(${target} PRIVATE ${name}="${path}")
    endforeach()
endfunction()

# Writes the tests that pr_add_test added to tests.json in the build directory. It runs once every directory has added
# its targets and its tests.
function(pr_write_tests)
    get_property(names GLOBAL PROPERTY PR_TESTS)
    set(entries "")
    foreach (name IN LISTS names)
        foreach (field COMMAND ENVIRONMENT WORKING_DIRECTORY PASS TIMEOUT KIND)
            get_property(${field} GLOBAL PROPERTY PR_TEST_${name}_${field})
        endforeach()
        list(GET COMMAND 0 first)
        if (TARGET ${first})
            list(REMOVE_AT COMMAND 0)
            list(PREPEND COMMAND "$<TARGET_FILE:${first}>")
            if (CMAKE_CROSSCOMPILING_EMULATOR)
                list(PREPEND COMMAND ${CMAKE_CROSSCOMPILING_EMULATOR})
            endif()
        endif()
        set(words "")
        foreach (word IN LISTS COMMAND)
            pr_json_string(quoted "${word}")
            list(APPEND words "${quoted}")
        endforeach()
        list(JOIN words ", " words)
        set(variables "")
        foreach (variable IN LISTS ENVIRONMENT)
            string(FIND "${variable}" "=" equals)
            string(SUBSTRING "${variable}" 0 ${equals} key)
            math(EXPR start "${equals} + 1")
            string(SUBSTRING "${variable}" ${start} -1 value)
            pr_json_string(key "${key}")
            pr_json_string(value "${value}")
            list(APPEND variables "${key}: ${value}")
        endforeach()
        list(JOIN variables ", " variables)
        get_property(paths GLOBAL PROPERTY PR_TEST_DIRECTORIES_${name})
        set(directories "")
        foreach (path IN LISTS paths)
            string(REPLACE "=" ";" path "${path}")
            list(GET path 0 source)
            list(GET path 1 target)
            pr_json_string(source "${source}")
            pr_json_string(target "${target}")
            list(APPEND directories "${source}: ${target}")
        endforeach()
        list(JOIN directories ", " directories)
        pr_json_string(quotedName "${name}")
        pr_json_string(directory "${WORKING_DIRECTORY}")
        pr_json_string(pass "${PASS}")
        string(CONCAT entry "  {\"name\": ${quotedName}, \"kind\": \"${KIND}\", \"command\": [${words}], "
            "\"directory\": ${directory}, \"environment\": {${variables}}, "
            "\"directories\": {${directories}}, \"pass\": ${pass}, \"timeout\": ${TIMEOUT}}")
        list(APPEND entries "${entry}")
    endforeach()
    list(JOIN entries ",\n" entries)
    file(GENERATE OUTPUT ${PROJECT_BINARY_DIR}/tests.json CONTENT "[\n${entries}\n]\n")
endfunction()

# Adds the doctest binary `target` as a test (pr_add_test), if the host runs it or the build's emulator does, as the
# simulator's runner does for the build for a UIKit platform's simulator, and a device's for Android's. A build for a
# UIKit platform's devices only builds it. Each ENVIRONMENT variable, as <name>=<value>, is set for its run.
#
#   pr_add_tests(<target> [ENVIRONMENT <name>=<value>...])
function(pr_add_tests target)
    cmake_parse_arguments(PARSE_ARGV 1 TESTS "" "" "ENVIRONMENT")
    if (NOT PR_UIKIT OR CMAKE_CROSSCOMPILING_EMULATOR)
        pr_add_test(${target} KIND doctest COMMAND ${target} ENVIRONMENT ${TESTS_ENVIRONMENT})
    endif()
endfunction()

# One test binary per module, named after it, which links the module, the toolkit and the tests' main(). The module is
# a library of the engine, or a library of test support. It runs as pr_add_tests registers it, with its ENVIRONMENT.
#
#   pr_module_tests(<module> <source>... [ENVIRONMENT <name>=<value>...])
function(pr_module_tests module)
    cmake_parse_arguments(PARSE_ARGV 1 MODULE "" "" "ENVIRONMENT")
    add_executable(${module}_tests ${MODULE_UNPARSED_ARGUMENTS})
    if (TARGET prax::${module})
        set(tested prax::${module})
    else()
        set(tested ${module})
    endif()
    target_link_libraries(${module}_tests PRIVATE ${tested} prax::core_cpp test_main pr_warnings)
    pr_add_tests(${module}_tests ENVIRONMENT ${MODULE_ENVIRONMENT})
endfunction()

# One stress binary per module, named after it, which ./dev.sh stress <module> runs and the unit tests do not: doctest's
# cases, of the sources stress_<module>[_<topic>].cpp beside the module's unit tests, that check more than a unit test
# holds. It links the module, the toolkit, the tests' main() and what the stress tests share (tools/harness/stress.h).
# The files of the module's tests/fixtures, if it has them, are in PR_FIXTURES_DIR.
#
#   pr_module_stress(<module> <source>...)
function(pr_module_stress module)
    add_executable(${module}_stress ${ARGN})
    if (TARGET prax::${module})
        set(tested prax::${module})
    else()
        set(tested ${module})
    endif()
    target_link_libraries(${module}_stress PRIVATE ${tested} prax::core_cpp test_main harness_stress pr_warnings)
    if (EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures)
        pr_test_directories(${module}_stress PR_FIXTURES_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures)
    endif()
endfunction()

# A module's tests that need a web page, such as those that draw through a page's canvases or on its WebGPU: on the web,
# a page, <module>_page_tests.html, that `./dev.sh test web` runs in headless Chrome. The page links the module where
# it is a library, as an example's is not. Each PRELOAD packages a file into the
# page as <host path>@<page path>, since a page reads no files of the host. Elsewhere, nothing is built.
#
#   pr_page_tests(<module> <source>... [PRELOAD <host path>@<page path>...])
function(pr_page_tests module)
    if (NOT EMSCRIPTEN)
        return()
    endif()
    cmake_parse_arguments(PARSE_ARGV 1 PAGE "" "" "PRELOAD")
    set(name ${module}_page_tests)
    add_executable(${name} ${PAGE_UNPARSED_ARGUMENTS})
    set(tested "")
    if (TARGET prax::${module})
        set(tested prax::${module})
    elseif (TARGET ${module})
        get_target_property(type ${module} TYPE)
        if (NOT type STREQUAL "EXECUTABLE")
            set(tested ${module})
        endif()
    endif()
    target_link_libraries(${name} PRIVATE ${tested} prax::core_cpp test_main pr_warnings)
    set(shell ${PROJECT_SOURCE_DIR}/tools/harness/page_tests.html)
    set_target_properties(${name} PROPERTIES SUFFIX ".html" PR_WEB_PAGE TRUE)
    # The tests wait for the page's work as they wait for a device's anywhere, so the program suspends while the page
    # runs it (JSPI), which the WebGPU backend's waits use.
    target_link_options(${name} PRIVATE "--shell-file=${shell}" -sEXIT_RUNTIME=1 -sJSPI)
    set_property(TARGET ${name} APPEND PROPERTY LINK_DEPENDS ${shell})
    pr_web_preload(${name} ${PAGE_PRELOAD})
endfunction()

# A module's tests that need an application's process on Android, whose virtual machine and services a program of the
# shell's lacks: an application, <module>_app_tests, that `./dev.sh test android` launches. Elsewhere, and in a build
# without lib/app's Android backend, nothing is built.
#
#   pr_app_tests(<module> <source>...)
function(pr_app_tests module)
    if (NOT PR_APP_ANDROID)
        return()
    endif()
    set(name ${module}_app_tests)
    pr_program(${name} ${ARGN})
    target_link_libraries(${name} PRIVATE prax::${module} prax::app_android prax::core_cpp test_main pr_warnings)
    pr_android_package(${name})
    pr_add_test(${name} KIND doctest COMMAND ${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE_DIR:${name}>/${name}.apk)
endfunction()

# Packages files into a web page's file system, each as <host path>@<page path>. The linker reads them from a response
# file, so that a page's command line stays within Windows' limit however many files the page packages.
#
#   pr_web_preload(<target> <host path>@<page path>...)
function(pr_web_preload target)
    if (NOT ARGN)
        return()
    endif()
    set(content "")
    foreach (file IN LISTS ARGN)
        string(APPEND content "--preload-file \"${file}\"\n")
    endforeach()
    set(response ${CMAKE_CURRENT_BINARY_DIR}/${target}_preload.rsp)
    file(GENERATE OUTPUT ${response} CONTENT "${content}")
    target_link_options(${target} PRIVATE "@${response}")
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS ${response})
endfunction()

# A program that a tools/ runner drives, built on the module it exercises and the harnesses' support.
#
#   pr_harness(<name> <module> <source>...)
function(pr_harness name module)
    add_executable(${name} ${ARGN})
    target_link_libraries(${name} PRIVATE ${module} harness pr_warnings)
endfunction()

# Signs the application bundle of the program `target` whole and ad hoc, after it is built, which is after its resources
# are staged (pr_stage_resources), since a signature seals what the bundle holds. The linker signs only the executable.
# A signature of the whole bundle binds its Info.plist and so its identifier, which notifications need, and the
# simulator installs only a signed bundle. Called in the directory that declares the target.
#
#   pr_sign_bundle(<target>)
function(pr_sign_bundle target)
    add_custom_command(TARGET ${target} POST_BUILD COMMAND codesign --force --sign - $<TARGET_BUNDLE_DIR:${target}>
        VERBATIM)
endfunction()

# The identity that signs the macOS programs that the developer runs (pr_sign_program): the SHA-1 hash of a code signing
# identity in the keychain, or empty for none. It defaults to the first Apple Development identity in the keychain,
# found when the build is configured.
if (APPLE AND NOT PR_UIKIT AND NOT DEFINED PR_MACOS_SIGNING_IDENTITY)
    execute_process(COMMAND security find-identity -v -p codesigning OUTPUT_VARIABLE identities ERROR_QUIET)
    string(REGEX MATCH "([0-9A-F]+) \"Apple Development: [^\"]*\"" found "${identities}")
    set(PR_MACOS_SIGNING_IDENTITY "${CMAKE_MATCH_1}" CACHE STRING
        "The SHA-1 hash of the identity that signs macOS programs, or empty to leave them signed ad hoc")
endif()

# Signs the macOS program `target` with the developer's identity (PR_MACOS_SIGNING_IDENTITY), as org.prax.<target>,
# after it is built. A signature of an identity names the program by its identifier and its team, which a rebuild keeps,
# where an ad hoc signature names it by the hash of its code, which a rebuild changes. The keychain grants its items by
# that name, so a program signed this way keeps the access that the user allowed across rebuilds. Without an identity,
# the program keeps the ad hoc signature that the linker gives it.
#
#   pr_sign_program(<target>)
function(pr_sign_program target)
    if (NOT APPLE OR PR_UIKIT OR "${PR_MACOS_SIGNING_IDENTITY}" STREQUAL "")
        return()
    endif()
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND codesign --force --timestamp=none --sign ${PR_MACOS_SIGNING_IDENTITY} --identifier org.prax.${target}
                $<TARGET_FILE:${target}>
        VERBATIM)
endfunction()

# Adds Java sources to `target`, which the package of each Android program that links it compiles (pr_android_package).
#
#   pr_java_sources(<target> <source>...)
function(pr_java_sources target)
    foreach (source IN LISTS ARGN)
        get_filename_component(path "${source}" ABSOLUTE)
        set_property(TARGET ${target} APPEND PROPERTY PR_JAVA_SOURCES "${path}")
    endforeach()
endfunction()

# The JDK, the SDK's build tools and its platform's classes, which package an Android application, the key that signs
# it, and the Android that it is written for. ./dev.sh fetches the first three and makes the key (tools/build/android.py).
if (PR_ANDROID)
    set(PR_ANDROID_JAVA_HOME "" CACHE PATH "The JDK that compiles and packages an Android application")
    set(PR_ANDROID_BUILD_TOOLS "" CACHE PATH "The Android SDK's build tools")
    set(PR_ANDROID_PLATFORM_JAR "" CACHE FILEPATH "The android.jar of the Android SDK's platform")
    set(PR_ANDROID_KEYSTORE "" CACHE FILEPATH "The key that signs Android packages, whose password is `android`")
    set(PR_ANDROID_TARGET_SDK "36" CACHE STRING "The API level that Android applications are written for")
endif()

# Adds `name`, an example or an app, from its sources: an executable, or on Android the shared library that its package's
# activity loads (pr_android_package).
#
#   pr_program(<name> <source>...)
function(pr_program name)
    if (PR_ANDROID)
        add_library(${name} SHARED ${ARGN})
        set_target_properties(${name} PROPERTIES PR_PROGRAM TRUE
            LIBRARY_OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
    else()
        add_executable(${name} ${ARGN})
    endif()
endfunction()

# Packages the Android program `target` (pr_program) as <target>.apk, the application org.prax.<target>, once it is
# linked, with its resources and the Java sources of the libraries that it links, which pr_stage_resources finds once
# every target is declared. The application is debuggable unless the build is a Release, which lets the runner that
# launches it hand it arguments and an environment. Called in the directory that declares the target.
#
#   pr_android_package(<target>)
function(pr_android_package target)
    get_property(scripts GLOBAL PROPERTY PR_RESOURCES_DIR)
    set(work ${PROJECT_BINARY_DIR}/packages/${target})
    set_property(TARGET ${target} PROPERTY PR_ANDROID_PACKAGE ${work})
    set(PR_ANDROID_PROGRAM ${target})
    string(REGEX REPLACE "^android-" "" PR_ANDROID_MIN_SDK "${ANDROID_PLATFORM}")
    set(PR_ANDROID_DEBUGGABLE true)
    if (CMAKE_BUILD_TYPE STREQUAL "Release")
        set(PR_ANDROID_DEBUGGABLE false)
    endif()
    configure_file(${scripts}/android_manifest.xml.in ${work}/AndroidManifest.xml @ONLY)
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS ${work}/AndroidManifest.xml
        ${scripts}/android_package.cmake)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -DMANIFEST=${work}/AndroidManifest.xml -DLIBRARY=$<TARGET_FILE:${target}>
            -DSTRIP=${CMAKE_STRIP} -DABI=${CMAKE_ANDROID_ARCH_ABI} -DJAVA_LIST=${work}/java.txt
            -DRESOURCES=$<TARGET_FILE_DIR:${target}>/${target}.resources -DWORK=${work}/build
            -DOUTPUT=$<TARGET_FILE_DIR:${target}>/${target}.apk -DMIN_SDK=${PR_ANDROID_MIN_SDK}
            -DJAVA_HOME=${PR_ANDROID_JAVA_HOME} -DBUILD_TOOLS=${PR_ANDROID_BUILD_TOOLS}
            -DPLATFORM_JAR=${PR_ANDROID_PLATFORM_JAR} -DKEYSTORE=${PR_ANDROID_KEYSTORE}
            -P ${scripts}/android_package.cmake
        VERBATIM)
endfunction()

# Makes `target`, an example or an app, an application bundle for the UIKit platform that the build targets,
# org.prax.<target>, which the simulator installs and launches (tools/build/simulator.py). Its Info.plist is
# cmake/uikit_info.plist.in, with the platform's own keys. With MULTIPLE_SCENES, the application may show several scenes
# where the device does, as an iPad does, which lib/app's Multiple window model needs. The bundle is signed whole and ad
# hoc once its resources are staged (pr_sign_bundle), as the simulator requires of what it installs. A device needs the
# developer's signature instead, which tools/build/device.py applies when it installs the bundle.
#
#   pr_uikit_bundle(<target> [MULTIPLE_SCENES])
function(pr_uikit_bundle target)
    cmake_parse_arguments(PARSE_ARGV 1 arg "MULTIPLE_SCENES" "" "")
    set(PR_UIKIT_MULTIPLE_SCENES false)
    if (arg_MULTIPLE_SCENES)
        set(PR_UIKIT_MULTIPLE_SCENES true)
    endif()
    set(PR_UIKIT_SCENE_KEYS "")
    set(PR_UIKIT_PLATFORM_KEYS "")
    if (PR_IOS)
        set(PR_UIKIT_DEVICE_FAMILIES "        <integer>1</integer>\n        <integer>2</integer>")
        string(CONCAT PR_UIKIT_PLATFORM_KEYS
            "    <key>LSRequiresIPhoneOS</key>\n    <true/>\n"
            "    <key>UILaunchScreen</key>\n    <dict/>\n"
            "    <key>UISupportedInterfaceOrientations</key>\n    <array>\n"
            "        <string>UIInterfaceOrientationPortrait</string>\n"
            "        <string>UIInterfaceOrientationPortraitUpsideDown</string>\n"
            "        <string>UIInterfaceOrientationLandscapeLeft</string>\n"
            "        <string>UIInterfaceOrientationLandscapeRight</string>\n    </array>\n"
            "    <key>CADisableMinimumFrameDurationOnPhone</key>\n    <true/>")
    elseif (PR_TVOS)
        set(PR_UIKIT_DEVICE_FAMILIES "        <integer>3</integer>")
    else()
        # visionOS opens the application in a window, rather than in a space of its own.
        set(PR_UIKIT_DEVICE_FAMILIES "        <integer>7</integer>")
        string(CONCAT PR_UIKIT_SCENE_KEYS
            "        <key>UIApplicationPreferredDefaultSceneSessionRole</key>\n"
            "        <string>UIWindowSceneSessionRoleApplication</string>")
    endif()
    # The bundle's properties fill in the rest of the template when CMake writes the bundle.
    set(plist ${CMAKE_CURRENT_BINARY_DIR}/${target}_info.plist.in)
    configure_file(${PROJECT_SOURCE_DIR}/cmake/uikit_info.plist.in ${plist} @ONLY)
    set_target_properties(${target} PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_GUI_IDENTIFIER org.prax.${target}
        MACOSX_BUNDLE_BUNDLE_NAME ${target}
        MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
        MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
        MACOSX_BUNDLE_INFO_PLIST ${plist})
    pr_sign_bundle(${target})
endfunction()
