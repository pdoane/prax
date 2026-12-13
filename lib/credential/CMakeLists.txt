# Credentials: the interface, the secret stores that the build enables, and their selector.
pr_library(credential INCLUDE include
    src/credential.cpp
)
target_link_libraries(pr_credential PUBLIC prax::core PRIVATE prax::core_cpp)

pr_backend(credential keychain INCLUDE backends/keychain/include SOURCES
    backends/keychain/src/credential_keychain.cpp
    LINK "-framework Security" "-framework CoreFoundation"
)
pr_backend(credential windows INCLUDE backends/windows/include SOURCES
    backends/windows/src/credential_windows.cpp
    LINK advapi32
)
pr_backend(credential memory INCLUDE backends/memory/include SOURCES
    backends/memory/src/credential_memory.cpp
)

# The secret store selector, which only programs link.
pr_select(credential INCLUDE select/include SOURCES select/src/credential_select.cpp)

if (PR_DEVELOP)
    pr_module_tests(credential
        tests/test_credential.cpp
        tests/test_credential_c.c
    )
    target_link_libraries(credential_tests PRIVATE prax::credential_select)
    target_link_libraries(credential_tests PRIVATE prax::credential_memory)
    if (TARGET pr_credential_keychain)
        target_link_libraries(credential_tests PRIVATE prax::credential_keychain)
        target_sources(credential_tests PRIVATE backends/keychain/tests/test_credential_keychain.cpp)
    endif()
    if (TARGET pr_credential_windows)
        target_link_libraries(credential_tests PRIVATE prax::credential_windows)
        target_sources(credential_tests PRIVATE backends/windows/tests/test_credential_windows.cpp)
    endif()
endif()
