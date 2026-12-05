# XHR: XMLHttpRequest and FileReader, a script's requests through its client, and their script bindings, whose client
# is a window.
pr_library(xhr INCLUDE include
    src/xhr.cpp
    src/xhr_file_reader.cpp
)
target_link_libraries(pr_xhr PUBLIC prax::dom prax::fetch PRIVATE prax::core_cpp prax::charset prax::mime prax::url)

pr_library(xhr_js INCLUDE js/include
    js/src/xhr_js.cpp
)
target_link_libraries(pr_xhr_js PUBLIC prax::xhr prax::js prax::dom_js
                                PRIVATE prax::fetch prax::fetch_js prax::url prax::url_js prax::webidl_js
                                        prax::webidl_js_cpp prax::core_cpp)

if (PR_DEVELOP)
    pr_module_tests(xhr tests/test_xhr.cpp tests/test_xhr_c.c)
endif()
