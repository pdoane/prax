# The development build's tools, a directory for each concept that dev.sh names: what the harnesses share, the suites'
# harnesses, the stress tests' harnesses, the shell, the CLI of the applications, the viewer, the benchmarks, the
# browsers that the engine is compared with, and the captured pages' checks.
add_subdirectory(harness)
add_subdirectory(shell)
# The rest run on the host, as dev.sh runs them (PR_TOOLS). A build without them, such as the web's and those for UIKit's
# platforms, has only what the libraries' tests run: the harnesses that the tests share, and the shell.
if (NOT PR_TOOLS)
    return()
endif()
add_subdirectory(prax)
add_subdirectory(suite)
add_subdirectory(stress)
add_subdirectory(viewer)
add_subdirectory(bench)
add_subdirectory(browsers)
add_subdirectory(pages)
