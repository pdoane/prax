# Processes: the interface, the backends that the build enables, and their selector.
pr_library(process INCLUDE include
    src/process.cpp
)
target_link_libraries(pr_process PUBLIC prax::core PRIVATE prax::core_cpp)

# The backends that start the system's processes, over the pipes that a thread of each process serves.
pr_backend_shared(process piped SOURCES backends/shared/src/process_shared_piped.cpp LINK prax::process)
pr_backend(process posix SHARED piped INCLUDE backends/posix/include SOURCES backends/posix/src/process_posix.cpp)
pr_backend(process windows SHARED piped INCLUDE backends/windows/include SOURCES
    backends/windows/src/process_windows.cpp)

# The launcher selector, which only programs link.
pr_select(process INCLUDE select/include SOURCES select/src/process_select.cpp)

# Its tests start the system's processes.
if (PR_DEVELOP AND (TARGET pr_process_posix OR TARGET pr_process_windows))
    pr_module_tests(process
        tests/test_process.cpp
        tests/test_process_c.c
    )
    target_link_libraries(process_tests PRIVATE prax::process_select)
    target_link_libraries(process_tests PRIVATE prax::file harness_files)
    if (TARGET pr_process_posix)
        target_link_libraries(process_tests PRIVATE prax::process_posix)
    endif()
    if (TARGET pr_process_windows)
        target_link_libraries(process_tests PRIVATE prax::process_windows)
    endif()
endif()
