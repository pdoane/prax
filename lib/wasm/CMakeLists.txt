# WebAssembly: the binary format's decoder and validator, a compiler to the interpreter's instructions, the interpreter,
# and the stores that instances run in.
pr_library(wasm INCLUDE include
    src/wasm.cpp
    src/wasm_compile.cpp
    src/wasm_decode.cpp
    src/wasm_exec.c
    src/wasm_handler.c
    src/wasm_simd.c
    src/wasm_types.cpp
)
target_link_libraries(pr_wasm PUBLIC prax::core PRIVATE prax::core_cpp)

# WebAssembly's JavaScript interface in lib/js.
pr_library(wasm_js INCLUDE js/include
    js/src/wasm_js.cpp
)
target_link_libraries(pr_wasm_js PUBLIC prax::wasm prax::js PRIVATE prax::core_cpp prax::mime)

pr_library(wasm_quickjs INCLUDE quickjs/include
    quickjs/src/wasm_quickjs.cpp
)
target_link_libraries(pr_wasm_quickjs PUBLIC prax::wasm prax::quickjs PRIVATE prax::webidl_quickjs_cpp
                                      prax::core_quickjs_cpp)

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

if (PR_DEVELOP)
    pr_module_tests(wasm_quickjs
        quickjs/tests/test_wasm_quickjs.cpp
    )
    target_link_libraries(wasm_quickjs_tests PRIVATE prax::core_quickjs_cpp)
endif()
