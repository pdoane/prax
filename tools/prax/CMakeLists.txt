# The prax CLI: it launches Prax's applications under a supervisor, and drives them through their hosts' commands over
# MCP. The package installs it, so a project that builds on Prax drives its own applications as Prax does.
add_executable(prax prax.cpp session.cpp)
target_include_directories(prax PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(prax PRIVATE prax::core_cpp prax::file prax::file_select prax::http prax::http_select prax::json
                                   prax::mcp prax::net prax::clock_select prax::net_select prax::process
                                   prax::process_select pr_warnings)
install(TARGETS prax RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
