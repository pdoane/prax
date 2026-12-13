# OAuth: signing in to a provider from an application on the user's own device, and refreshing tokens, over lib/http.
pr_library(oauth INCLUDE include
    src/oauth.cpp
)
target_link_libraries(pr_oauth PUBLIC prax::core prax::http PRIVATE prax::core_cpp prax::json prax::net prax::url)

# The tests run over the null network, whose clock they move, with a provider of their own behind an HTTP source of
# their own.
if (PR_DEVELOP AND PR_NET_NULL)
    pr_module_tests(oauth tests/test_oauth.cpp tests/test_oauth_c.c)
    target_link_libraries(oauth_tests PRIVATE prax::oauth prax::http prax::net prax::net_null)
endif()
