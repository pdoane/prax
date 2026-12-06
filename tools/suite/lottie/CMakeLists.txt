# The references of the Lottie suites, which players other than the engine draw.

if (PR_WEBVIEW_WEBKIT)
    # The Lottie references that players in the system's browser draw, which tools/suite/reftest.py drives.
    pr_harness(lottie_reference prax::app lottie_reference.cpp)
    target_link_libraries(lottie_reference PRIVATE harness_png prax::app prax::app_select prax::webview)
    target_link_libraries(lottie_reference PRIVATE prax::webview_select)
endif()
