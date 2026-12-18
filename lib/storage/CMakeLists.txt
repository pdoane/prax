# Storage: the store interface with its memory and disk stores, and the database.
pr_library(storage INCLUDE include
    src/storage.cpp
    src/storage_database.cpp
    src/storage_disk.cpp
    src/storage_format.cpp
    src/storage_index.cpp
    src/storage_memory.cpp
)
target_link_libraries(pr_storage PUBLIC prax::core prax::clock prax::file prax::task PRIVATE prax::core_cpp)

if (PR_DEVELOP)
    pr_module_tests(storage
        tests/test_storage.cpp
        tests/test_storage_database.cpp
        tests/test_storage_c.c
        tests/storage_fixture.cpp
    )
    target_link_libraries(storage_tests PRIVATE prax::task_builtin)
    target_link_libraries(storage_tests PRIVATE prax::file prax::task harness_files simulated_disk)
    target_compile_definitions(storage_tests PRIVATE PR_STORAGE_TEST_DIR="${CMAKE_CURRENT_BINARY_DIR}/storage_tests_files")

    pr_module_stress(storage tests/stress_storage_database.cpp tests/storage_fixture.cpp)
    target_link_libraries(storage_stress PRIVATE prax::file harness_files simulated_disk)
    target_compile_definitions(storage_stress PRIVATE PR_STORAGE_TEST_DIR="${CMAKE_CURRENT_BINARY_DIR}/storage_stress_files")

    # A process that commits to a database alongside others, which the stress test starts and kills at any moment, on a
    # platform that starts processes.
    if (TARGET pr_process_posix OR TARGET pr_process_windows)
        add_executable(storage_worker tests/storage_worker.cpp)
        target_link_libraries(storage_worker PRIVATE prax::file_select prax::storage prax::core_cpp pr_warnings)
        add_dependencies(storage_stress storage_worker)
        target_link_libraries(storage_stress PRIVATE prax::process prax::process_select)
        target_compile_definitions(storage_stress PRIVATE PR_STORAGE_WORKER="$<TARGET_FILE:storage_worker>")
    endif()
endif()
