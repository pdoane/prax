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

pr_library(xhr_quickjs INCLUDE quickjs/include
    quickjs/src/xhr_quickjs.cpp
    quickjs/src/xhr_file_reader_quickjs.cpp
)
target_link_libraries(pr_xhr_quickjs PUBLIC prax::xhr prax::quickjs PRIVATE prax::dom prax::dom_quickjs
                                     prax::fetch_quickjs prax::html
                                     prax::url_quickjs prax::webidl_quickjs_cpp prax::core_quickjs_cpp)

if (PR_DEVELOP)
    pr_module_tests(xhr tests/test_xhr.cpp tests/test_xhr_c.c)
endif()
