# Web IDL's error names, and its lib/js layers, which bind interfaces as Web IDL specifies.
pr_library(webidl INCLUDE include
    src/webidl.cpp
    GENERATED webidl
    src/webidl_error.cpp
)
target_link_libraries(pr_webidl PUBLIC prax::core PRIVATE prax::core_cpp)

# DOMException in lib/js.
pr_library(webidl_js INCLUDE js/include
    js/src/webidl_js.cpp
)
target_link_libraries(pr_webidl_js PUBLIC prax::js PRIVATE prax::webidl prax::core_cpp)

# The layer that the bindings of every module to lib/js are written with.
pr_library(webidl_js_cpp INCLUDE js_cpp/include
    js_cpp/src/webidl_js_binding.cpp
)
target_link_libraries(pr_webidl_js_cpp PUBLIC prax::js prax::webidl_js prax::core_cpp PRIVATE prax::webidl)

if (PR_DEVELOP)
    pr_module_tests(webidl
        tests/test_webidl.cpp
    )
endif()
