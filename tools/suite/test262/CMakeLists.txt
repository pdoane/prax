# The harnesses of the test262 suite (tools/suite/test262/test262.py): test262's tests in lib/js, and in QuickJS, which
# lib/js's conformance is read against.
pr_harness(js_test262 prax::js js_test262.cpp)
target_link_libraries(js_test262 PRIVATE prax::core_cpp)
pr_harness(quickjs_test262 prax::quickjs quickjs_test262.cpp)
target_link_libraries(quickjs_test262 PRIVATE prax::core_cpp)
