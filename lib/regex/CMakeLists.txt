# Regular expressions in RE2's syntax, matched in time that grows with the pattern and the text together, and in
# ECMAScript's, matched by backtracking.
pr_library(regex INCLUDE include
    src/regex.cpp
    src/regex_ecma.cpp
)
target_link_libraries(pr_regex PUBLIC prax::core PRIVATE prax::core_cpp prax::unicode)

if (PR_DEVELOP)
    pr_module_tests(regex
        tests/test_regex.cpp
        tests/test_regex_c.c
        tests/test_regex_ecma.cpp
    )
endif()
