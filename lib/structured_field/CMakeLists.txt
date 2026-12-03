# Structured field values (RFC 9651): the items, lists and dictionaries that HTTP fields are written as.
pr_library(structured_field INCLUDE include
    src/structured_field.cpp
)
target_link_libraries(pr_structured_field PUBLIC prax::core PRIVATE prax::core_cpp)

if (PR_DEVELOP)
    pr_module_tests(structured_field
        tests/test_structured_field.cpp
        tests/test_structured_field_c.c
    )
endif()
