# One warning set, pr_warnings, for every target of the engine, and for the comparisons with other implementations
# (compare/), which are a project of their own. Under MSVC, some warnings are off because they fire on the C API's
# design: a C function returning a record that has C++ constructors under __cplusplus (C4190), a record's anonymous
# union or struct (C4201), and a record that ends in a flexible array (C4200). Others are off because the other
# compilers' warnings below check the same code more precisely: conversions and comparisons between integer types
# (C4244, C4245, C4267, C4018, C4389), which MSVC reports where a closed set's enum constant converts to the set's
# integer type; shadowing (C4456, C4457, C4458); and the flow analysis that guesses at uninitialized variables and
# unreachable code (C4701, C4703, C4702). Negating an unsigned value (C4146), truncating a constant in a cast (C4310),
# adding constants of different enums (C5054), an array rvalue decaying in C (C4223), padding a structure to the
# alignment that a field requests (C4324), and a switch over backends of which the build has none (C4065) are deliberate.
#
# PR_WARNINGS_AS_ERRORS, which the project that includes this file sets, makes every warning an error.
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
        /wd4458 /wd4701 /wd4703 /wd4702 /wd4146 /wd4310 /wd5054 /wd4223 /wd4324 /wd4065>
    $<$<COMPILE_LANG_AND_ID:C,GNU>:${_pr_gnu_warnings}>
    $<$<COMPILE_LANG_AND_ID:CXX,GNU>:${_pr_gnu_warnings}>
    $<$<AND:$<NOT:$<C_COMPILER_ID:MSVC,GNU>>,$<COMPILE_LANGUAGE:C,CXX,OBJCXX>>:${_pr_wall} -Wshadow -Wconversion
        -Wsign-conversion -Wimplicit-fallthrough -Wcast-align -Wcast-qual -Wundef -Wdouble-promotion
        -Wmissing-prototypes -Wunreachable-code -Wformat=2 -Wunused-parameter>
    $<$<COMPILE_LANG_AND_ID:CXX,Clang,AppleClang>:-Wzero-as-null-pointer-constant>
    $<$<COMPILE_LANG_AND_ID:CXX,Clang,AppleClang>:-Wnullability-completeness -Wcomma -Wextra-semi>
    $<$<COMPILE_LANG_AND_ID:C,Clang,AppleClang>:-Wnullability-completeness -Wcomma>
)
if (PR_WARNINGS_AS_ERRORS)
    target_compile_options(pr_warnings INTERFACE $<$<C_COMPILER_ID:MSVC>:/WX>
        $<$<AND:$<NOT:$<C_COMPILER_ID:MSVC>>,$<COMPILE_LANGUAGE:C,CXX,OBJCXX>>:-Werror>)
endif()
