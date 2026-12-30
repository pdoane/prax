# The minimum (README.md, CMake version). shader_library.cmake, tools/package and compare state it too.
cmake_minimum_required(VERSION 3.28)
# The oldest of Apple's systems that Prax runs on. shader_library.cmake states them too.
if (CMAKE_SYSTEM_NAME MATCHES "^(iOS|tvOS)$")
    set(PR_OLDEST_APPLE_SYSTEM 17.0)
elseif (CMAKE_SYSTEM_NAME STREQUAL "visionOS")
    set(PR_OLDEST_APPLE_SYSTEM 2.0)
else()
    set(PR_OLDEST_APPLE_SYSTEM 14.0)
endif()
# Where Prax is built on its own, Apple builds target Apple Silicon and the oldest system. A build that includes Prax
# chooses its own, and Prax checks them below. These precede project(), which reads them.
if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(CMAKE_OSX_ARCHITECTURES arm64 CACHE STRING "The architectures that Apple builds target")
    if (NOT CMAKE_OSX_DEPLOYMENT_TARGET)
        set(CMAKE_OSX_DEPLOYMENT_TARGET ${PR_OLDEST_APPLE_SYSTEM} CACHE STRING "The oldest system that the build runs on"
            FORCE)
    endif()
endif()
project(prax
    VERSION 0.1.0
    DESCRIPTION "C libraries for GUI applications and games"
    LANGUAGES C CXX)
# The Apple backends are Objective-C++.
if (APPLE)
    enable_language(OBJCXX)
endif()

# The platforms that Prax runs on (README.md): macOS 14 or newer on Apple Silicon, iOS and tvOS 17 or newer, visionOS 2
# or newer, and Windows 10 version 1809 or newer. A build that targets an older system or another architecture fails
# here rather than in a library's sources. On Windows, the system headers then declare only what 1809 has.
if (CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    set(PR_MACOS ON)
elseif (CMAKE_SYSTEM_NAME STREQUAL "iOS")
    set(PR_IOS ON)
elseif (CMAKE_SYSTEM_NAME STREQUAL "tvOS")
    set(PR_TVOS ON)
elseif (CMAKE_SYSTEM_NAME STREQUAL "visionOS")
    set(PR_VISIONOS ON)
endif()
# The platforms whose applications are UIKit's.
if (PR_IOS OR PR_TVOS OR PR_VISIONOS)
    set(PR_UIKIT ON)
endif()
# visionOS's immersive spaces are SwiftUI's, so lib/app's UIKit backend has Swift there. Swift compiles for the
# platform's devices or for its simulator, as the SDK is. A program links through clang unless it has Swift of its own,
# and finds the Swift runtime that a library's Swift asks for in PR_SWIFT_LINK_DIRECTORIES. swiftc links through clang,
# which takes the SDK as its sysroot only when told, and which takes the C++ library once for each of the C++ languages.
if (PR_VISIONOS)
    if (CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
        set(CMAKE_Swift_COMPILER_TARGET arm64-apple-xros${PR_OLDEST_APPLE_SYSTEM}-simulator)
        set(swift_platform xrsimulator)
    else()
        set(CMAKE_Swift_COMPILER_TARGET arm64-apple-xros${PR_OLDEST_APPLE_SYSTEM})
        set(swift_platform xros)
    endif()
    enable_language(Swift)
    set(CMAKE_Swift_LINKER_PREFERENCE_PROPAGATES OFF)
    # The compiler may be the shim in /usr/bin, which xcrun resolves to the toolchain's.
    execute_process(COMMAND xcrun --find swiftc OUTPUT_VARIABLE swiftc OUTPUT_STRIP_TRAILING_WHITESPACE
                    COMMAND_ERROR_IS_FATAL ANY)
    cmake_path(GET swiftc PARENT_PATH swift_bin)
    set(PR_SWIFT_LINK_DIRECTORIES ${CMAKE_OSX_SYSROOT}/usr/lib/swift ${swift_bin}/../lib/swift/${swift_platform})
    list(APPEND PR_BUILD_LINK_OPTIONS
        "$<$<LINK_LANGUAGE:Swift>:SHELL:-Xclang-linker -isysroot -Xclang-linker ${CMAKE_OSX_SYSROOT}>"
        "$<$<LINK_LANGUAGE:Swift>:LINKER:-no_warn_duplicate_libraries>")
endif()
if (APPLE)
    if (CMAKE_OSX_ARCHITECTURES)
        set(PR_OSX_ARCHITECTURES ${CMAKE_OSX_ARCHITECTURES})
    else()
        set(PR_OSX_ARCHITECTURES ${CMAKE_SYSTEM_PROCESSOR})
    endif()
    if (NOT PR_OSX_ARCHITECTURES STREQUAL "arm64")
        message(FATAL_ERROR "Prax runs on Apple Silicon only, and this build targets ${PR_OSX_ARCHITECTURES}")
    endif()
    if (CMAKE_OSX_DEPLOYMENT_TARGET AND CMAKE_OSX_DEPLOYMENT_TARGET VERSION_LESS PR_OLDEST_APPLE_SYSTEM)
        message(FATAL_ERROR "Prax runs on ${CMAKE_SYSTEM_NAME} ${PR_OLDEST_APPLE_SYSTEM} or newer, and this build "
                            "targets ${CMAKE_OSX_DEPLOYMENT_TARGET}")
    endif()
elseif (WIN32)
    list(APPEND PR_BUILD_COMPILE_DEFINITIONS WINVER=0x0A00 _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000006)
endif()

# What the build makes. By default it makes the libraries, and installs them where Prax is built on its own. A
# development build (./dev.sh) adds their tests and what the tests drive, with warnings as errors, and by default the
# tools that check and measure them (PR_TOOLS). Prax beside other implementations is a project of its own (compare/),
# and so are the applications of other toolkits that embed it (embed/).
option(PR_DEVELOP "Build the tests, and by default the tools, with warnings as errors" OFF)
# The tools of a development build that run beside the tests: the suites' harnesses, the viewer, the benchmarks, the
# browsers' hosts and the pages' checks. Without them a development build has the tests and what the tests drive, as
# the builds for the web and for UIKit's platforms do.
include(CMakeDependentOption)
cmake_dependent_option(PR_TOOLS "Build the development tools" ON
    "PR_DEVELOP;NOT EMSCRIPTEN;NOT PR_UIKIT" OFF)
option(PR_EXAMPLES "Build the examples" OFF)
option(PR_APPS "Build the apps" OFF)
option(PR_INSTALL "Install the libraries, their headers and the CMake package" ${PROJECT_IS_TOP_LEVEL})

# Optional parts of libraries. A program that does not need a part can leave out its tables. If a part is left out, a
# request for it reports NotSupported or finds no charset. A development build tests every part, so it needs them all.
option(PR_CHARSET_LEGACY "Decode and encode the Encoding Standard's legacy single-byte and multi-byte charsets" ON)
if (PR_DEVELOP AND NOT PR_CHARSET_LEGACY)
    message(FATAL_ERROR "PR_DEVELOP tests every charset, so it needs PR_CHARSET_LEGACY")
endif()
# The languages whose locale data lib/intl keeps, by their subtags, and en-US whatever the list says, the locale that
# ECMA-402's DefaultLocale falls back to. A development build of some languages runs the tests of the
# languages that it keeps and skips the rest (./dev.sh build languages).
set(PR_INTL_LANGUAGES "" CACHE STRING
    "The languages whose locale data lib/intl keeps, as en;ja, or every language's where empty")
# The languages whose hyphenation rules lib/text builds in, by their language subtags (pr/text_hyphen.h). A program
# adds the rules of any other language to a registry itself.
set(PR_TEXT_HYPHEN_LANGUAGES "" CACHE STRING
    "The languages whose hyphenation rules lib/text builds in, as en;de, or every language's where empty")

# The platform's build configuration (docs/platform.md).
set(PR_USER_CONFIG "" CACHE FILEPATH "A header that binds platform facilities at compile time")
option(PR_PLATFORM_MIMALLOC "Allocate with mimalloc where the build leaves memory to the default backends" OFF)
# Assertions are checked without NDEBUG, as in a Debug build, and in every build with PR_ASSERTIONS, as in the
# development build's default configuration (pr/assert.h).
option(PR_ASSERTIONS "Check assertions whatever the build type" OFF)
# Profiling's scopes are recorded in a build with PR_PERF, as in every configuration of the development build but release
# and the sanitizers', and compile to nothing elsewhere (pr/perf.h).
option(PR_PERF "Record profiling's scopes (pr/perf.h)" OFF)
# The web runs a program on one thread unless its page has shared memory, which Prax does not ask of it.
if (EMSCRIPTEN)
    set(PR_PLATFORM_THREADS_DEFAULT OFF)
else()
    set(PR_PLATFORM_THREADS_DEFAULT ON)
endif()
option(PR_PLATFORM_THREADS "Start threads where the build leaves threads to the default backends"
    ${PR_PLATFORM_THREADS_DEFAULT})

# The font bundles whose files the build fetches into font_bundle in the build directory, for the tools, the examples
# and the apps (lib/font_bundle/font_bundle.cmake). Every bundle by default; a build that runs only the tests, such as
# CI's, can fetch fewer. The tests read the fonts they need from the test data (cmake/test_data.cmake), the bundles'
# among them. A consumer fetches its own with pr_font_bundle_fetch.
if (PR_DEVELOP OR PR_EXAMPLES OR PR_APPS)
    set(PR_FONT_BUNDLES_DEFAULT Complete NotoMono Standard14 Plex NerdFontSymbols)
else()
    set(PR_FONT_BUNDLES_DEFAULT "")
endif()
set(PR_FONT_BUNDLES "${PR_FONT_BUNDLES_DEFAULT}" CACHE STRING "The font bundles that the build fetches")

# A lean build, which fetches only what its tests read, replaces the options above that decide what it fetches
# (cmake/lean.cmake).
option(PR_LEAN "Build the development build's tests and what they drive, and fetch only what they read" OFF)
include(cmake/lean.cmake)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# The public headers are a C API, so they are compiled as C as well.
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# Link-time optimization compiles a library to what only the same compiler's link reads, so whoever links the program
# chooses it: a development build for its own programs, and a consumer's project for a source tree that it adds or a
# package that it installs.
if (PR_DEVELOP)
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
endif()
set(CMAKE_POLICY_DEFAULT_CMP0069 NEW)

# A profile build is optimized as the release build is, with the line tables that a profiler maps its samples to source
# lines with and frame pointers to walk stacks by. Link-time optimization makes the objects that hold the line tables
# as it links, which Apple's linker deletes unless told where to keep them: each target's in a directory of its own,
# where dsymutil finds them.
option(PR_PROFILE "Keep line tables and frame pointers in an optimized build, for a profiler" OFF)
if (PR_PROFILE)
    if (MSVC)
        list(APPEND PR_BUILD_COMPILE_OPTIONS /Z7)
        list(APPEND PR_BUILD_LINK_OPTIONS /DEBUG)
    else()
        list(APPEND PR_BUILD_COMPILE_OPTIONS -gline-tables-only -fno-omit-frame-pointer)
    endif()
    if (APPLE)
        list(APPEND PR_BUILD_LINK_OPTIONS "LINKER:-object_path_lto,${CMAKE_BINARY_DIR}/lto/$<TARGET_PROPERTY:NAME>")
        file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/lto")
    endif()
endif()
# The library uses no C++ modules, so no source is scanned for them.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
# Each library once on a link line, which the linker would otherwise warn about when a library comes again after one
# that depends on it.
set(CMAKE_LINK_LIBRARIES_STRATEGY REORDER_FREELY)

# An x86-64 build targets x86-64-v3, whose F16C converts a half float in an instruction, as arm64 does, and the
# carry-less multiplication that every processor of that level has, which CRC-32 folds with. Every target builds for it,
# the third-party ones included. MSVC's intrinsics need no option.
if (CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
    list(APPEND PR_BUILD_COMPILE_OPTIONS $<IF:$<C_COMPILER_ID:MSVC>,/arch:AVX2,-march=x86-64-v3>
        $<$<NOT:$<C_COMPILER_ID:MSVC>>:-mpclmul>)
endif()

# The option that keeps a compiler from fusing a multiply and an add into one operation, which rounds once, for code
# that must round each as the source writes it: Clang's, through clang-cl's escape for it, and none for MSVC, which fuses
# only where /fp:contract asks it to.
if (CMAKE_C_COMPILER_ID STREQUAL "MSVC")
    set(PR_NO_FP_CONTRACT "")
elseif (CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    set(PR_NO_FP_CONTRACT /clang:-ffp-contract=off)
else()
    set(PR_NO_FP_CONTRACT -ffp-contract=off)
endif()

# MSVC reads sources as UTF-8, preprocesses as the standard says, and lets an object hold more sections than its
# default, which the generated tables pass.
if (MSVC)
    # clang-cl's preprocessor conforms already.
    list(APPEND PR_BUILD_COMPILE_OPTIONS /utf-8 $<$<C_COMPILER_ID:MSVC>:/Zc:preprocessor> /bigobj)
    # The C library's standard functions, such as fopen, and its POSIX ones, such as dup, are not deprecated in favor of
    # Microsoft's own.
    list(APPEND PR_BUILD_COMPILE_DEFINITIONS _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS)
    # A program's main thread gets 8 MB of stack on macOS and Linux, and 1 MB on Windows unless the program reserves
    # more. The build's programs reserve 8 MB, as the other platforms give.
    list(APPEND PR_BUILD_LINK_OPTIONS /STACK:8388608)
    # clang-cl calls compiler-rt's builtins for what has no instruction, such as division of 128-bit integers and the
    # conversion of a double to _Float16, which MSVC's runtime does not provide. Every program links them.
    if (CMAKE_C_COMPILER_ID STREQUAL "Clang")
        set(target "")
        if (CMAKE_C_COMPILER_TARGET)
            set(target --target=${CMAKE_C_COMPILER_TARGET})
        endif()
        execute_process(COMMAND ${CMAKE_C_COMPILER} ${target} /clang:--rtlib=compiler-rt /clang:-print-libgcc-file-name
            OUTPUT_VARIABLE PR_CLANG_BUILTINS OUTPUT_STRIP_TRAILING_WHITESPACE)
        if (NOT EXISTS "${PR_CLANG_BUILTINS}")
            message(FATAL_ERROR "clang-cl names no compiler-rt builtins library: ${PR_CLANG_BUILTINS}")
        endif()
        list(APPEND PR_BUILD_LINK_OPTIONS "${PR_CLANG_BUILTINS}")
    endif()
    # The default build, RelWithDebInfo, inlines as the release build does. CMake's flags for it inline only what is
    # marked inline (/Ob1), as Clang's do not, and a profile of it would not show where the release build's time goes.
    foreach (language C CXX)
        string(REPLACE "/Ob1" "/Ob2" CMAKE_${language}_FLAGS_RELWITHDEBINFO "${CMAKE_${language}_FLAGS_RELWITHDEBINFO}")
    endforeach()
endif()

# A library that adapts a platform facility, such as lib/compress's codec of Apple's Compression library, links the
# facility's system library for every program that links the library. A program that does not use the facility then
# loads none of it.
if (APPLE)
    list(APPEND PR_BUILD_LINK_OPTIONS LINKER:-dead_strip_dylibs)
    # A program exports nothing: no library loads it or looks up its symbols. Without exports, the linker binds the weak
    # definitions that C++ emits for inline functions and templates within the program, rather than leaving dyld to
    # coalesce each of them at launch, which in a Debug build costs a large program tens of milliseconds every time it
    # starts.
    list(APPEND PR_BUILD_LINK_OPTIONS "$<$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>:LINKER:-no_exported_symbols>")
endif()

# Emscripten's programs get 8 MB of stack, as the platforms' main threads do, and a heap that grows. WebAssembly's
# 128-bit SIMD, which every browser that runs WebAssembly well has, lets loops vectorize.
if (EMSCRIPTEN)
    list(APPEND PR_BUILD_COMPILE_OPTIONS -msimd128)
    list(APPEND PR_BUILD_LINK_OPTIONS -sSTACK_SIZE=8388608 -sALLOW_MEMORY_GROWTH=1)
    # Debug compiles with the optimizer's first level, and keeps its assertions. Without it, a function keeps each of its
    # temporaries in a WebAssembly local, and the frame of lib/js's interpreter grows so large that a few
    # nested calls of JavaScript exhaust the WebAssembly engine's own stack, which neither Node.js nor a browser lets a
    # page raise, long before lib/js's limit stops them.
    list(APPEND PR_BUILD_COMPILE_OPTIONS $<$<CONFIG:Debug>:-O1>)
endif()

if (PR_DEVELOP)
    # Warnings are errors in every target, whatever warnings each enables. Third-party targets build with their
    # warnings off (pr_third_party).
    set(CMAKE_COMPILE_WARNING_AS_ERROR ON)
    # The programs are in the build directory's root, where dev.sh and the runners find them.
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR})
    # Under Emscripten, the tests run under Node.js and read and write the host's files, and doctest's failed
    # requirements throw, which WebAssembly's own exceptions carry. A web page (PR_WEB_PAGE) reads only the files that
    # it packages.
    if (EMSCRIPTEN)
        list(APPEND PR_BUILD_COMPILE_OPTIONS -fwasm-exceptions)
        list(APPEND PR_BUILD_LINK_OPTIONS -fwasm-exceptions
            $<$<NOT:$<BOOL:$<TARGET_PROPERTY:PR_WEB_PAGE>>>:-sNODERAWFS=1>)
    endif()
endif()

include(GNUInstallDirs)
include(cmake/build.cmake)
include(cmake/backends.cmake)
include(cmake/resources.cmake)
include(cmake/dependencies.cmake)

# The backends that the libraries build (README.md). A library holds each of its backends that the build turns on, and
# a program that brings its own implementation of an interface turns the library's off. A backend is on by default
# where it is the platform's own API or the library's own code, and off where it builds on a third-party library. The
# tests, the tools, the examples and the apps build every backend that the platform supports.
if (CMAKE_SYSTEM_NAME MATCHES "^(Linux|Android)$")
    set(PR_LINUX ON)
endif()
if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(PR_LINUX_DESKTOP ON)
endif()
if (CMAKE_SYSTEM_NAME STREQUAL "Android")
    set(PR_ANDROID ON)
endif()
if (UNIX AND NOT APPLE AND NOT EMSCRIPTEN)
    set(PR_UNIX_OTHER ON)
endif()
# The targets whose system has sockets: every one but the web.
if (NOT EMSCRIPTEN)
    set(PR_SOCKETS ON)
endif()
# The targets whose C library has a DNS resolver (res_ninit, res_nsend and res_nclose), in libc, as in glibc from
# 2.34 and the BSDs, or in libresolv, as in Apple's and older glibc. Android's has none. It serves as the platform
# resolver where the platform has no other. PR_POSIX_RESOLVER_LIBRARY names the library that holds it, if libc does
# not.
if (UNIX AND NOT EMSCRIPTEN)
    include(CheckCSourceCompiles)
    set(resolver_source "
        #include <sys/types.h>
        #include <netinet/in.h>
        #include <arpa/nameser.h>
        #include <resolv.h>
        int main(void) {
            struct __res_state state;
            unsigned char query[512] = {0};
            unsigned char answer[512];
            if (res_ninit(&state) != 0)
                return 1;
            int size = res_nsend(&state, query, sizeof query, answer, sizeof answer);
            res_nclose(&state);
            return size < 0;
        }")
    check_c_source_compiles("${resolver_source}" PR_RESOLVER_IN_LIBC)
    if (NOT PR_RESOLVER_IN_LIBC)
        set(CMAKE_REQUIRED_LIBRARIES resolv)
        check_c_source_compiles("${resolver_source}" PR_RESOLVER_IN_LIBRESOLV)
        unset(CMAKE_REQUIRED_LIBRARIES)
    endif()
    if (PR_RESOLVER_IN_LIBC OR PR_RESOLVER_IN_LIBRESOLV)
        set(PR_POSIX_RESOLVER ON)
    endif()
    if (PR_RESOLVER_IN_LIBRESOLV)
        set(PR_POSIX_RESOLVER_LIBRARY resolv)
    endif()
endif()
if (PR_UNIX_OTHER AND PR_POSIX_RESOLVER)
    set(PR_POSIX_RESOLVER_DEFAULT ON)
endif()
# The systems whose Vulkan the Vulkan backend presents through.
if (PR_MACOS OR WIN32 OR PR_LINUX)
    set(PR_VULKAN_SYSTEM ON)
endif()
# The POSIX targets whose applications may start programs: the desktop systems, and not the mobile ones.
if (CMAKE_SYSTEM_NAME MATCHES "^(Darwin|Linux)$")
    set(PR_POSIX_PROCESSES ON)
endif()
if (PR_DEVELOP OR PR_EXAMPLES OR PR_APPS OR PR_UNIX_OTHER)
    find_package(OpenSSL 3...<4 QUIET)
endif()
# OpenSSL is a system's own library where neither Apple's nor Microsoft's TLS is, except on Android, whose applications
# bring theirs.
if (PR_UNIX_OTHER AND (OpenSSL_FOUND OR NOT PR_ANDROID))
    set(PR_TLS_OPENSSL_DEFAULT ON)
endif()
# The memory output and the null network stand in on the platforms that have no other.
if (NOT APPLE AND NOT WIN32 AND NOT PR_ANDROID AND NOT PR_LINUX_DESKTOP)
    set(PR_AUDIO_MEMORY_DEFAULT ON)
endif()
if (NOT PR_SOCKETS)
    set(PR_NET_NULL_DEFAULT ON)
endif()
pr_backend_option(PR_APP_APPKIT "lib/app's AppKit backend" "${PR_MACOS}" "${PR_MACOS}")
pr_backend_option(PR_APP_UIKIT "lib/app's UIKit backend" "${PR_UIKIT}" "${PR_UIKIT}")
pr_backend_option(PR_APP_ANDROID "lib/app's Android backend" "${PR_ANDROID}" "${PR_ANDROID}")
pr_backend_option(PR_APP_WIN32 "lib/app's Win32 backend" "${WIN32}" "${WIN32}")
pr_backend_option(PR_APP_WEB "lib/app's web backend" "${EMSCRIPTEN}" "${EMSCRIPTEN}")
pr_backend_option(PR_APP_WAYLAND "lib/app's Wayland backend" "${PR_LINUX_DESKTOP}" "${PR_LINUX_DESKTOP}")
pr_backend_option(PR_APP_X11 "lib/app's X11 backend" "${PR_LINUX_DESKTOP}" "${PR_LINUX_DESKTOP}")
pr_backend_option(PR_AUDIO_ANDROID "lib/audio's AAudio backend" "${PR_ANDROID}" "${PR_ANDROID}")
pr_backend_option(PR_AUDIO_APPLE "lib/audio's Core Audio backend" "${APPLE}" "${APPLE}")
pr_backend_option(PR_AUDIO_PULSE "lib/audio's PulseAudio backend" "${PR_LINUX_DESKTOP}" "${PR_LINUX_DESKTOP}")
pr_backend_option(PR_AUDIO_WINDOWS "lib/audio's WASAPI backend" "${WIN32}" "${WIN32}")
pr_backend_option(PR_AUDIO_MEMORY "lib/audio's memory backend" "${PR_AUDIO_MEMORY_DEFAULT}" ON)
pr_backend_option(PR_COMPRESS_BUILTIN "lib/compress's codecs of Prax's format libraries" ON ON)
pr_backend_option(PR_COMPRESS_APPLE "lib/compress's codec of Apple's Compression library" OFF "${APPLE}")
pr_backend_option(PR_CREDENTIAL_KEYCHAIN "lib/credential's store in the Keychain" "${APPLE}" "${APPLE}")
pr_backend_option(PR_CREDENTIAL_WINDOWS "lib/credential's store in the Credential Manager of Windows" "${WIN32}" "${WIN32}")
pr_backend_option(PR_CREDENTIAL_MEMORY "lib/credential's store in memory" OFF ON)
pr_backend_option(PR_DRAW_CPU "lib/draw's CPU renderer" ON ON)
pr_backend_option(PR_DRAW_CANVAS "lib/draw's Canvas 2D renderer" "${EMSCRIPTEN}" "${EMSCRIPTEN}")
pr_backend_option(PR_DRAW_TRIANGLES "lib/draw's triangles renderer" ON ON)
pr_backend_option(PR_DRAW_FRAGMENT "lib/draw's fragment renderer" ON ON)
pr_backend_option(PR_DRAW_SVG "lib/draw's SVG writer" ON ON)
pr_backend_option(PR_DRAW_PDF "lib/draw's PDF writer" ON ON)
pr_backend_option(PR_FETCH_BUILTIN "lib/fetch's built-in backend" ON ON)
pr_backend_option(PR_FONT_ANDROID "lib/font's Android backend of the system's fonts" "${PR_ANDROID}" "${PR_ANDROID}")
pr_backend_option(PR_FONT_CORETEXT "lib/font's CoreText backend of the system's fonts" "${APPLE}" "${APPLE}")
pr_backend_option(PR_FONT_DIRECTWRITE "lib/font's DirectWrite backend of the system's fonts" "${WIN32}" "${WIN32}")
pr_backend_option(PR_FONT_FONTCONFIG "lib/font's fontconfig backend of the system's fonts" "${PR_LINUX_DESKTOP}" "${PR_LINUX_DESKTOP}")
pr_backend_option(PR_FONT_FREETYPE "lib/font's FreeType hinter" OFF ON)
pr_backend_option(PR_GPU_METAL "lib/gpu's Metal backend" "${APPLE}" "${APPLE}")
pr_backend_option(PR_GPU_METAL4 "lib/gpu's Metal 4 backend, for experiments" OFF "${PR_MACOS}")
pr_backend_option(PR_GPU_D3D12 "lib/gpu's Direct3D 12 backend" "${WIN32}" "${WIN32}")
pr_backend_option(PR_GPU_D3D11 "lib/gpu's Direct3D 11 backend" "${WIN32}" "${WIN32}")
pr_backend_option(PR_GPU_VULKAN "lib/gpu's Vulkan backend" "${PR_LINUX}" "${PR_VULKAN_SYSTEM}")
pr_backend_option(PR_GPU_MEMORY "lib/gpu's memory backend" OFF ON)
pr_backend_option(PR_IMAGE_BUILTIN "lib/image's codecs of Prax's format libraries" ON ON)
pr_backend_option(PR_IMAGE_IMAGEIO "lib/image's codec of Apple's ImageIO" OFF "${APPLE}")
pr_backend_option(PR_IMAGE_SVG "lib/image's codec of SVG documents, drawn by lib/svg" ON ON)
pr_backend_option(PR_GPU_CANVAS2D "lib/gpu's Canvas 2D backend" "${EMSCRIPTEN}" "${EMSCRIPTEN}")
pr_backend_option(PR_GPU_WEBGPU "lib/gpu's WebGPU backend" "${EMSCRIPTEN}" "${EMSCRIPTEN}")
pr_backend_option(PR_CLOCK_APPLE "lib/clock's clock of Apple's platforms" "${APPLE}" "${APPLE}")
pr_backend_option(PR_CLOCK_POSIX "lib/clock's clock through POSIX" "${UNIX}" "${UNIX}")
pr_backend_option(PR_CLOCK_WINDOWS "lib/clock's clock of Windows" "${WIN32}" "${WIN32}")
pr_backend_option(PR_FILE_POSIX "lib/file's POSIX file system" "${UNIX}" "${UNIX}")
pr_backend_option(PR_FILE_WINDOWS "lib/file's Windows file system" "${WIN32}" "${WIN32}")
pr_backend_option(PR_RESOURCE_ANDROID "lib/resource's resources in an Android package" "${PR_ANDROID}" "${PR_ANDROID}")
pr_backend_option(PR_RESOURCE_APPLE "lib/resource's resources in an Apple bundle" "${APPLE}" "${APPLE}")
pr_backend_option(PR_RESOURCE_LINUX "lib/resource's resources beside a Linux executable" "${PR_LINUX}" "${PR_LINUX}")
pr_backend_option(PR_RESOURCE_WEB "lib/resource's resources on the web" "${EMSCRIPTEN}" "${EMSCRIPTEN}")
pr_backend_option(PR_RESOURCE_WINDOWS "lib/resource's resources beside a Windows executable" "${WIN32}" "${WIN32}")
pr_backend_option(PR_HTTP_BUILTIN "lib/http's built-in backend" ON ON)
pr_backend_option(PR_HTTP_ANDROID "lib/http's backend of Android's HttpsURLConnection" "${PR_ANDROID}" "${PR_ANDROID}")
pr_backend_option(PR_DNS_ANDROID "lib/dns's resolver of Android" "${PR_ANDROID}" "${PR_ANDROID}")
pr_backend_option(PR_DNS_APPLE "lib/dns's resolver of DNS Service Discovery" "${APPLE}" "${APPLE}")
pr_backend_option(PR_DNS_WINDOWS "lib/dns's resolver of the DNS Client service" "${WIN32}" "${WIN32}")
pr_backend_option(PR_DNS_POSIX "lib/dns's resolver of the C library" "${PR_POSIX_RESOLVER_DEFAULT}"
    "${PR_POSIX_RESOLVER}")
pr_backend_option(PR_DNS_HTTPS "lib/dns's resolver over HTTPS" OFF ON)
pr_backend_option(PR_MEDIA_APPLE "lib/media's AVFoundation backend" "${APPLE}" "${APPLE}")
pr_backend_option(PR_MEDIA_WINDOWS "lib/media's Media Foundation backend" "${WIN32}" "${WIN32}")
pr_backend_option(PR_MEDIA_BUILTIN "lib/media's built-in backend" ON ON)
pr_backend_option(PR_MEDIA_WEB "lib/media's web backend, over a page's video element" "${EMSCRIPTEN}" "${EMSCRIPTEN}")
pr_backend_option(PR_NET_SOCKETS "lib/net's backend over the system's sockets" "${PR_SOCKETS}" "${PR_SOCKETS}")
pr_backend_option(PR_NET_NULL "lib/net's null network, whose loop its owner runs" "${PR_NET_NULL_DEFAULT}" ON)
pr_backend_option(PR_PROCESS_POSIX "lib/process's POSIX backend" "${PR_POSIX_PROCESSES}" "${PR_POSIX_PROCESSES}")
pr_backend_option(PR_PROCESS_WINDOWS "lib/process's Windows backend" "${WIN32}" "${WIN32}")
pr_backend_option(PR_SURFACE_COMPOSITOR_SERVICES "lib/surface's CompositorServices backend of immersive sessions"
                  "${PR_VISIONOS}" "${PR_VISIONOS}")
pr_backend_option(PR_SYNTAX_TREESITTER "lib/syntax's tree-sitter languages" OFF ON)
pr_backend_option(PR_TASK_BUILTIN "lib/task's built-in backend" ON ON)
pr_backend_option(PR_TEXT_BUILTIN "lib/text's built-in shaper" ON ON)
pr_backend_option(PR_TEXT_HARFBUZZ "lib/text's HarfBuzz shaper" OFF ON)
pr_backend_option(PR_TEXT_KB "lib/text's kb shaper" OFF ON)
pr_backend_option(PR_TEXT_CORETEXT "lib/text's CoreText shaper" OFF "${APPLE}")
pr_backend_option(PR_TLS_ANDROID "lib/tls's backend of Android's SSLEngine" "${PR_ANDROID}" "${PR_ANDROID}")
pr_backend_option(PR_TLS_APPLE "lib/tls's Network.framework backend" "${APPLE}" "${APPLE}")
pr_backend_option(PR_TLS_SCHANNEL "lib/tls's SChannel backend" "${WIN32}" "${WIN32}")
pr_backend_option(PR_TLS_OPENSSL "lib/tls's OpenSSL backend" "${PR_TLS_OPENSSL_DEFAULT}" "${OpenSSL_FOUND}")
pr_backend_option(PR_WEBSOCKET_BUILTIN "lib/websocket's built-in backend" ON ON)
pr_backend_option(PR_WEBVIEW_WEBKIT "lib/webview's WebKit backend" "${PR_MACOS}" "${PR_MACOS}")
pr_backend_option(PR_WEBVIEW_WEBVIEW2 "lib/webview's WebView2 backend" "${WIN32}" "${WIN32}")
include(lib/font_bundle/font_bundle.cmake)

# What the shaders are compiled for (pr_slang): a library for each backend.
set(PR_SLANG_METAL_OPTIONS "")
if (APPLE)
    set(PR_SHADER_TARGETS metal)
    # A metallib runs on the platform that it was compiled for: macOS, or the devices or the simulator of a UIKit
    # platform.
    if (PR_MACOS)
        set(PR_METAL_SDK macosx)
    else()
        if (PR_IOS)
            set(PR_METAL_SDK iphone)
        elseif (PR_TVOS)
            set(PR_METAL_SDK appletv)
        else()
            set(PR_METAL_SDK xr)
        endif()
        if (CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
            string(APPEND PR_METAL_SDK simulator)
        else()
            string(APPEND PR_METAL_SDK os)
        endif()
    endif()
    # Xcode installs the Metal compiler apart from itself, as the Metal Toolchain.
    if (NOT DEFINED PR_GPU_METAL_SHADER_SOURCE)
        execute_process(COMMAND xcrun -sdk ${PR_METAL_SDK} metal --version RESULT_VARIABLE metal_missing
                        OUTPUT_QUIET ERROR_QUIET)
        if (metal_missing)
            set(metal_missing ON)
            message(STATUS "Prax: no Metal Toolchain, so the device compiles the shaders (PR_GPU_METAL_SHADER_SOURCE)")
        else()
            set(metal_missing OFF)
        endif()
    endif()
    option(PR_GPU_METAL_SHADER_SOURCE "Compile Metal's shaders as the program runs, not in the build" ${metal_missing})
    set(PR_SLANG_METAL_OPTIONS METAL_SDK ${PR_METAL_SDK} METAL_SOURCE ${PR_GPU_METAL_SHADER_SOURCE})
elseif (WIN32)
    set(PR_SHADER_TARGETS dxil)
    if (PR_GPU_D3D11)
        list(APPEND PR_SHADER_TARGETS dxbc)
    endif()
endif()
if (PR_GPU_WEBGPU)
    list(APPEND PR_SHADER_TARGETS wgsl)
endif()
if (PR_GPU_VULKAN)
    include(cmake/vulkan_headers.cmake)
    # Vulkan has two shader targets, the baseline and local read (cmake/shader_library.cmake). The build compiles those
    # that the system's drivers support. KosmicKrisp on Apple's systems and the drivers on Windows lack dynamic rendering
    # local read, so they get only the baseline. Other systems compile both.
    if (APPLE OR WIN32)
        list(APPEND PR_SHADER_TARGETS spirv)
    else()
        list(APPEND PR_SHADER_TARGETS spirv_local_read spirv)
    endif()
endif()
pr_slang_options(TARGETS ${PR_SHADER_TARGETS} INCLUDE ${PROJECT_SOURCE_DIR}/lib/gpu/include
                 ${PR_SLANG_METAL_OPTIONS})


# Where the build's programs find the font bundles' files.
set(PR_FONT_BUNDLE_DIR "${PROJECT_BINARY_DIR}/font_bundle")
if (PR_FONT_BUNDLES)
    pr_font_bundle_fetch("${PR_FONT_BUNDLE_DIR}" ${PR_FONT_BUNDLES})
endif()

if (PR_DEVELOP)
    # The files that the tests read.
    include(cmake/test_data.cmake)
    # The runners, the tests' servers and the tools' tests are Python.
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    # The test framework, whose header every test includes by its path under the checkout (doctest/doctest.h).
    pr_dependency_available(doctest)
    add_library(doctest INTERFACE)
    add_library(doctest::doctest ALIAS doctest)
    target_include_directories(doctest SYSTEM INTERFACE ${doctest_SOURCE_DIR})
endif()

# The tables that the generators write, which the libraries compile.
include(cmake/generate.cmake)

add_subdirectory(lib)
if (PR_DEVELOP)
    add_subdirectory(tools)
endif()
# The examples run where lib/app has a backend.
if (PR_EXAMPLES AND (PR_MACOS OR PR_UIKIT OR PR_ANDROID OR WIN32 OR PR_LINUX_DESKTOP OR EMSCRIPTEN))
    add_subdirectory(examples)
endif()
# The apps run on the desktop and on UIKit's platforms.
if (PR_APPS AND (PR_MACOS OR PR_UIKIT OR PR_ANDROID OR WIN32 OR PR_LINUX_DESKTOP))
    add_subdirectory(apps)
endif()
if (PR_INSTALL)
    include(cmake/install.cmake)
endif()
pr_stage_resources()
pr_build_options(${CMAKE_CURRENT_SOURCE_DIR})
if (PR_DEVELOP)
    pr_write_tests()
endif()
