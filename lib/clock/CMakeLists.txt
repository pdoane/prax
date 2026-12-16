# Clocks: the interface and the manual clock, the system's clocks that the build enables, and their selector.
pr_library(clock INCLUDE include
    src/clock.cpp
)
target_link_libraries(pr_clock PUBLIC prax::core PRIVATE prax::core_cpp)

# The system's clocks.
pr_backend(clock apple INCLUDE backends/apple/include SOURCES backends/apple/src/clock_apple.cpp)
pr_backend(clock posix INCLUDE backends/posix/include SOURCES backends/posix/src/clock_posix.cpp)
pr_backend(clock windows INCLUDE backends/windows/include SOURCES backends/windows/src/clock_windows.cpp)

# The clock selector, which only programs link.
pr_select(clock INCLUDE select/include SOURCES select/src/clock_select.cpp)

if (PR_DEVELOP)
    pr_module_tests(clock
        tests/test_clock.cpp
        tests/test_clock_c.c
    )
    target_link_libraries(clock_tests PRIVATE prax::clock_select)
endif()
