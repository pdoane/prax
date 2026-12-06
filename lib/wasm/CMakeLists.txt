# WebAssembly: the binary format's decoder and validator, a compiler to the interpreter's instructions, the interpreter,
# and the stores that instances run in.
pr_library(wasm INCLUDE include
    src/wasm.cpp
    src/wasm_compile.cpp
    src/wasm_decode.cpp
    src/wasm_exec.c
    src/wasm_handler.c
    src/wasm_types.cpp
    GENERATED wasm
    src/wasm_simd.c
)
target_link_libraries(pr_wasm PUBLIC prax::core PRIVATE prax::core_cpp)

# WebAssembly's JavaScript interface in lib/js.
pr_library(wasm_js INCLUDE js/include
    js/src/wasm_js.cpp
)
target_link_libraries(pr_wasm_js PUBLIC prax::wasm prax::js PRIVATE prax::core_cpp prax::mime)

if (PR_DEVELOP)
    pr_module_tests(wasm
        tests/test_wasm.cpp
        tests/test_wasm_c.c
    )
    pr_module_tests(wasm_js
        js/tests/test_wasm_js.cpp
    )
    target_link_libraries(wasm_js_tests PRIVATE prax::js)
endif()

