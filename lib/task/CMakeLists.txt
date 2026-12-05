# Task pools: the interface, the enabled backend, and its selector.
pr_library(task INCLUDE include
    src/task.cpp
)
target_link_libraries(pr_task PUBLIC prax::core PRIVATE prax::core_cpp)

pr_backend(task builtin INCLUDE backends/builtin/include SOURCES backends/builtin/src/task_builtin.cpp)

# The pool selector, which only programs link.
pr_select(task INCLUDE select/include SOURCES select/src/task_select.cpp)

if (PR_DEVELOP)
    pr_module_tests(task
        tests/test_task.cpp
        tests/test_task_c.c
    )
    if (TARGET pr_task_builtin)
        target_link_libraries(task_tests PRIVATE prax::task_builtin)
        target_sources(task_tests PRIVATE backends/builtin/tests/test_task_builtin.cpp)
    endif()
endif()
