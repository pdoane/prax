# MathML: its elements, their attributes and the operator dictionary, their hints, and what they give their boxes.
pr_library(mathml INCLUDE include
    src/mathml.cpp
    src/mathml_attribute.cpp
    src/mathml_boxes.cpp
    src/mathml_element.cpp
    src/mathml_hints.cpp
    src/mathml_operator.cpp
    GENERATED mathml
    src/mathml_dictionary.cpp
)
target_link_libraries(pr_mathml PUBLIC prax::dom PRIVATE prax::core_cpp prax::css prax::layout prax::text prax::unicode)

# MathML's elements in lib/js.
pr_library(mathml_js INCLUDE js/include
    js/src/mathml_js.cpp
)
target_link_libraries(pr_mathml_js PUBLIC prax::mathml prax::js prax::dom_js PRIVATE prax::core_cpp)

if (PR_DEVELOP)
    pr_module_tests(mathml
        tests/test_mathml.cpp
        tests/test_mathml_c.c
        tests/test_mathml_layout.cpp
        tests/test_mathml_style.cpp
    )
    target_link_libraries(mathml_tests PRIVATE prax::css prax::dom prax::html prax::unicode prax::font prax::text
                                               prax::layout)
    target_link_libraries(mathml_tests PRIVATE prax::text_harfbuzz)
    target_link_libraries(mathml_tests PRIVATE test_files)
    target_compile_definitions(mathml_tests PRIVATE PR_FONTS_DIR="${PR_TEST_FONTS_DIR}")
endif()
