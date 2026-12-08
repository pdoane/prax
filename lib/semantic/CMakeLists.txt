# Semantics: what drawn content means, as a tree of roles, names, values, states and actions whose leaves are the keys
# of draw lists' marks, which accessibility, automation and tagged formats read alike.
pr_library(semantic INCLUDE include
    src/semantic.cpp
)
target_link_libraries(pr_semantic PUBLIC prax::geom prax::json PRIVATE prax::core_cpp)

if (PR_DEVELOP)
    pr_module_tests(semantic
        tests/test_semantic.cpp
        tests/test_semantic_c.c
    )
endif()
