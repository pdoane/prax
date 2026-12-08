# Commands: an application's verbs by id, each with the parameters that its callers' arguments are checked against, which
# key bindings, menus, palettes and automation run alike.
pr_library(command INCLUDE include
    src/command.cpp
)
target_link_libraries(pr_command PUBLIC prax::json PRIVATE prax::core_cpp)

if (PR_DEVELOP)
    pr_module_tests(command
        tests/test_command.cpp
        tests/test_command_c.c
    )
    target_link_libraries(command_tests PRIVATE prax::json)
endif()
