# Application hosts: the runtime of an application over lib/app, with its built-in commands, and automation over MCP on
# a network that the application gives it.
pr_library(app_host INCLUDE include
    src/app_host.cpp
)
target_link_libraries(pr_app_host PUBLIC prax::clock prax::app prax::command prax::compress prax::core prax::file prax::net
                                  PRIVATE prax::core_cpp prax::mcp prax::png prax::semantic)

if (PR_DEVELOP AND TARGET pr_net_sockets)
    pr_net_tests(app_host_tests tests/test_app_host.cpp tests/test_app_host_c.c)
    target_link_libraries(app_host_tests PRIVATE prax::app_host prax::app prax::command prax::http prax::http_select
                                                 prax::file prax::json prax::semantic harness_files)
endif()
