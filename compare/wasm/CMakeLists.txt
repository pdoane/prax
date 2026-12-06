# lib/wasm's interpreter beside wasm3's, built from its core sources without its WASI and libc bindings.

pr_dependency_available(wasm3)
add_library(wasm3 STATIC
    ${wasm3_SOURCE_DIR}/source/m3_bind.c ${wasm3_SOURCE_DIR}/source/m3_code.c ${wasm3_SOURCE_DIR}/source/m3_compile.c
    ${wasm3_SOURCE_DIR}/source/m3_core.c ${wasm3_SOURCE_DIR}/source/m3_emit.c ${wasm3_SOURCE_DIR}/source/m3_env.c
    ${wasm3_SOURCE_DIR}/source/m3_exec.c ${wasm3_SOURCE_DIR}/source/m3_function.c ${wasm3_SOURCE_DIR}/source/m3_info.c
    ${wasm3_SOURCE_DIR}/source/m3_module.c ${wasm3_SOURCE_DIR}/source/m3_optimize.c
    ${wasm3_SOURCE_DIR}/source/m3_parse.c)
target_include_directories(wasm3 SYSTEM PUBLIC ${wasm3_SOURCE_DIR}/source)
compare_third_party(wasm3)

compare_program(wasm_compare wasm_compare.cpp)
target_link_libraries(wasm_compare PRIVATE prax::wasm wasm3)
