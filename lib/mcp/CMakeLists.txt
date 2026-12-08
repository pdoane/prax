# The Model Context Protocol: a server of tools for agents, and its Streamable HTTP transport over lib/http's server.
pr_library(mcp INCLUDE include
    src/mcp.cpp
    src/mcp_http.cpp
)
target_link_libraries(pr_mcp PUBLIC prax::json prax::net PRIVATE prax::core_cpp prax::http)

# Its tests run over the platform's sockets (lib/net).
if (PR_DEVELOP AND PR_NET_SOCKETS)
    pr_net_tests(mcp_tests tests/test_mcp.cpp tests/test_mcp_c.c)
    target_link_libraries(mcp_tests PRIVATE prax::mcp prax::http prax::http_select prax::json)
endif()
