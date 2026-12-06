# The harness of the test262 suite (tools/suite/test262/test262.py): test262's tests in lib/js, with ECMA-402's Intl.
pr_harness(js_test262 prax::js js_test262.cpp)
target_link_libraries(js_test262 PRIVATE prax::core_cpp prax::app prax::app_select prax::date_time prax::intl_js)
