# Resources: the interface, the backends that the build enables, and their selector.
pr_library(resource INCLUDE include
    src/resource.cpp
)
target_link_libraries(pr_resource PUBLIC prax::core PRIVATE prax::core_cpp)

# Where a platform keeps a program's resources as the files of a directory, and a file mapped through POSIX.
pr_backend_shared(resource directory SOURCES backends/shared/src/resource_shared_directory.cpp LINK prax::resource)
pr_backend_shared(resource posix SOURCES backends/shared/src/resource_shared_posix.cpp LINK prax::core)

pr_backend(resource android INCLUDE backends/android/include SOURCES
    backends/android/src/resource_android.cpp
    LINK android
)
pr_backend(resource apple SHARED directory posix INCLUDE backends/apple/include SOURCES
    backends/apple/src/resource_apple.cpp
    LINK "-framework CoreFoundation"
)
pr_backend(resource linux SHARED directory posix INCLUDE backends/linux/include SOURCES
    backends/linux/src/resource_linux.cpp
)
pr_backend(resource web SHARED directory posix INCLUDE backends/web/include SOURCES
    backends/web/src/resource_web.cpp
)
if (TARGET pr_resource_web)
    pr_js_library(pr_resource_web backends/web/src/resource_web.js)
endif()
pr_backend(resource windows SHARED directory INCLUDE backends/windows/include SOURCES
    backends/windows/src/resource_windows.cpp
)

# The resources selector, which only programs link.
pr_select(resource INCLUDE select/include SOURCES select/src/resource_select.cpp)

# Its tests read resources that the build stages for them.
if (PR_DEVELOP)
    pr_module_tests(resource
        tests/test_resource.cpp
    )
    target_link_libraries(resource_tests PRIVATE harness_resources)
    pr_resources(resource_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures@fixtures
                                ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/nested@resource_tests)
endif()
