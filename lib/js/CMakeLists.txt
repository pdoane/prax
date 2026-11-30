pr_library(js INCLUDE include
    src/js.cpp
    src/js_base64.cpp
    src/js_bigint.cpp
    src/js_builtins.cpp
    src/js_class.cpp
    src/js_collection.cpp
    src/js_compiler.cpp
    src/js_date.cpp
    src/js_generator.cpp
    src/js_heap.cpp
    src/js_interp.cpp
    src/js_iterator.cpp
    src/js_iterator_helpers.cpp
    src/js_array_async.cpp
    src/js_dispose.cpp
    src/js_atomics.cpp
    src/js_module.cpp
    src/js_json.cpp
    src/js_object.cpp
    src/js_parser.cpp
    src/js_promise.cpp
    src/js_observable_array.cpp
    src/js_proxy.cpp
    src/js_regexp.cpp
    src/js_serialize.cpp
    src/js_symbol.cpp
    src/js_typed_array.cpp
    src/js_weak_ref.cpp
)
target_link_libraries(pr_js PUBLIC prax::core prax::core_cpp prax::date_time prax::regex PRIVATE prax::json prax::unicode)
# A Number's operations round each to a double (ecma262/#sec-ecmascript-language-types-number-type), so no multiply and
# add fuse into one, which rounds once. MSVC fuses only where /fp:contract asks it to.
if (NOT MSVC)
    target_compile_options(pr_js PRIVATE -ffp-contract=off)
endif()
# The toolkit that bindings to lib/js are written with in C++.
pr_headers(pr_js PUBLIC js_cpp/include)

if (PR_DEVELOP)
    pr_module_tests(js tests/test_js.cpp tests/test_js_c.c tests/test_js_module.cpp tests/test_js_script.cpp)
    target_link_libraries(js_tests PRIVATE prax::date_time)
endif()
