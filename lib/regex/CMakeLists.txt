# Regular expressions in RE2's syntax, matched in time that grows with the pattern and the text together, and in
# ECMAScript's, matched by backtracking.
pr_library(regex INCLUDE include
    src/regex.cpp
    src/regex_ecma.cpp
    src/regex_range.cpp
)
target_link_libraries(pr_regex PUBLIC prax::core PRIVATE prax::core_cpp prax::unicode)

if (PR_DEVELOP)
    pr_module_tests(regex
        tests/test_regex.cpp
        tests/test_regex_c.c
        tests/test_regex_ecma.cpp
    )
    # The harness of the re2 suite, which tools/suite/re2.py drives.
    pr_harness(regex_re2 prax::regex tests/regex_re2.cpp)
    target_link_libraries(regex_re2 PRIVATE prax::core_cpp)
endif()
