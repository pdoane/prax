# Files: the interface, the system's file systems that the build enables, and their selector.
pr_library(file INCLUDE include
    src/file.cpp
)
target_link_libraries(pr_file PUBLIC prax::core PRIVATE prax::core_cpp)

# The system's file systems.
pr_backend(file posix INCLUDE backends/posix/include SOURCES backends/posix/src/file_posix.cpp)
pr_backend(file windows INCLUDE backends/windows/include SOURCES backends/windows/src/file_windows.cpp)

# The file system selector, which only programs link.
pr_select(file INCLUDE select/include SOURCES select/src/file_select.cpp)

# Its tests read and write the system's files, under a directory of the build's.
if (PR_DEVELOP AND (TARGET pr_file_posix OR TARGET pr_file_windows))
    pr_module_tests(file
        tests/test_file.cpp
        tests/test_file_c.c
    )
    target_link_libraries(file_tests PRIVATE harness_files prax::file_select)
    target_compile_definitions(file_tests PRIVATE PR_FILE_TEST_DIR="${CMAKE_CURRENT_BINARY_DIR}/file_tests_files")
    if (TARGET pr_file_posix)
        target_link_libraries(file_tests PRIVATE prax::file_posix)
        target_sources(file_tests PRIVATE backends/posix/tests/test_file_posix.cpp)
    endif()
    if (TARGET pr_file_windows)
        target_link_libraries(file_tests PRIVATE prax::file_windows)
        target_sources(file_tests PRIVATE backends/windows/tests/test_file_windows.cpp)
    endif()
endif()
