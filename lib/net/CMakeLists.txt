# Networks: the interface, the backends that the build enables, and their selector. A network makes connections, and
# listens for them where its backend can.
pr_library(net INCLUDE include
    src/net.cpp
    src/net_address.cpp
    src/net_backend.cpp
)
target_link_libraries(pr_net PUBLIC prax::core prax::clock PRIVATE prax::core_cpp)

# The network over the system's sockets: its loop is shared, and each platform's sockets are a source of their own,
# Winsock's on Windows and BSD sockets' elsewhere.
pr_backend(net sockets INCLUDE backends/sockets/include SOURCES backends/sockets/src/net_sockets.cpp)
if (TARGET pr_net_sockets)
    target_link_libraries(pr_net_sockets PUBLIC prax::clock)
    if (WIN32)
        target_sources(pr_net_sockets PRIVATE backends/sockets/src/net_sockets_platform_windows.cpp)
        target_link_libraries(pr_net_sockets PUBLIC ws2_32)
    else()
        target_sources(pr_net_sockets PRIVATE backends/sockets/src/net_sockets_platform_posix.cpp)
    endif()
endif()

pr_backend(net null INCLUDE backends/null/include SOURCES backends/null/src/net_null.cpp)
if (TARGET pr_net_null)
    target_link_libraries(pr_net_null PUBLIC prax::clock)
endif()

# The network selector, which only programs link.
pr_select(net INCLUDE select/include SOURCES select/src/net_select.cpp)
target_link_libraries(pr_net_select PUBLIC prax::clock)

if (PR_DEVELOP)
    # The tests of lib/net, lib/tls, lib/http and lib/fetch run against the servers of tools/harness/net_peer.py, which runs
    # each binary whole, through its peer (tools/harness/net_peer.h). They run over the platform's sockets.

    # Adds the test binary `name` that tools/harness/net_peer.py runs. With JAVA, what it tests calls Java on Android,
    # so there it is an application, whose process has the virtual machine that a program of the shell's lacks.
    function(pr_net_tests name)
        cmake_parse_arguments(PARSE_ARGV 1 NET "JAVA" "" "")
        set(program $<TARGET_FILE:${name}>)
        if (NET_JAVA AND PR_APP_ANDROID)
            pr_program(${name} ${NET_UNPARSED_ARGUMENTS})
            target_link_libraries(${name} PRIVATE prax::app_android)
            pr_android_package(${name})
            set(program $<TARGET_FILE_DIR:${name}>/${name}.apk)
        else()
            add_executable(${name} ${NET_UNPARSED_ARGUMENTS})
        endif()
        target_link_libraries(${name} PRIVATE net_peer prax::net_sockets prax::core_cpp test_main pr_warnings)
        pr_add_test(${name} COMMAND ${Python3_EXECUTABLE} -m tools.harness.net_peer
                    ${CMAKE_CROSSCOMPILING_EMULATOR} ${program}
                    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR} TIMEOUT 60)
    endfunction()

    if (TARGET pr_net_sockets)
        pr_net_tests(net_tests tests/test_net.cpp tests/test_net_c.c)
        target_link_libraries(net_tests PRIVATE prax::net)
        target_link_libraries(net_tests PRIVATE prax::net_null)
        if (TARGET pr_net_null)
            target_sources(net_tests PRIVATE backends/null/tests/test_net_null.cpp)
        endif()
    endif()
endif()
