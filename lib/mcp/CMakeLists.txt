# The Model Context Protocol: a server of tools for agents, its Streamable HTTP transport over lib/http's server, and a
# client of that transport over lib/http's exchanges.
pr_library(mcp INCLUDE include
    src/mcp.cpp
    src/mcp_client.cpp
    src/mcp_http.cpp
)
target_link_libraries(pr_mcp PUBLIC prax::http prax::json prax::net PRIVATE prax::core_cpp)

# Its tests run over the platform's sockets (lib/net).
if (PR_DEVELOP AND PR_NET_SOCKETS)
    pr_net_tests(mcp_tests tests/test_mcp.cpp tests/test_mcp_c.c)
    target_link_libraries(mcp_tests PRIVATE prax::mcp prax::http prax::http_select prax::json)
endif()
