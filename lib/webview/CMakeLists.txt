# Web views: the interface, the backends that the build enables, and their selector.
pr_library(webview INCLUDE include
    src/webview.cpp
)
target_link_libraries(pr_webview PUBLIC prax::core prax::app prax::geom prax::surface PRIVATE prax::core_cpp)

pr_backend(webview webkit INCLUDE backends/webkit/include SOURCES backends/webkit/src/webview_webkit.mm LINK prax::app)
if (TARGET pr_webview_webkit)
    set_source_files_properties(backends/webkit/src/webview_webkit.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    target_link_libraries(pr_webview_webkit PUBLIC "-framework AppKit" "-framework QuartzCore" "-framework WebKit")
endif()

# The WebView2 backend, over the WebView2 SDK, the NuGet package that its headers and loader come from. The runtime is
# the system's.
pr_backend(webview webview2 INCLUDE backends/webview2/include SOURCES backends/webview2/src/webview_webview2.cpp
    LINK prax::json)
if (TARGET pr_webview_webview2)
    pr_dependency(webview2
        URL https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/1.0.2903.40
        URL_HASH SHA256=ef128016dd1e51c59178c827ed5b8aa3322c57afa8675d930f8109505542ad74
        DOWNLOAD_NAME webview2.zip
        SOURCE_SUBDIR none
    )
    pr_dependency_available(webview2)
    if (CMAKE_SYSTEM_PROCESSOR MATCHES "ARM64|arm64|aarch64")
        set(PR_WEBVIEW2_ARCH arm64)
    else()
        set(PR_WEBVIEW2_ARCH x64)
    endif()
    # The loader is installed beside the libraries, which link it by its path.
    set(PR_WEBVIEW2_LOADER ${webview2_SOURCE_DIR}/build/native/${PR_WEBVIEW2_ARCH}/WebView2LoaderStatic.lib)
    if (PR_INSTALL)
        install(FILES ${PR_WEBVIEW2_LOADER} DESTINATION ${CMAKE_INSTALL_LIBDIR})
    endif()

    # The runtime version that the SDK's headers target, which the environment's options give the loader. The SDK's
    # own options class, which gives it, compiles under MSVC alone.
    file(STRINGS ${webview2_SOURCE_DIR}/build/native/include/WebView2EnvironmentOptions.h target_version
        REGEX "^#define CORE_WEBVIEW_TARGET_PRODUCT_VERSION L\"[0-9.]+\"$")
    string(REGEX MATCH "[0-9.]+\"$" target_version "${target_version}")
    string(REPLACE "\"" "" target_version "${target_version}")
    if (NOT target_version)
        message(FATAL_ERROR "the WebView2 SDK's headers name no target version")
    endif()
    target_compile_definitions(pr_webview_webview2 PRIVATE PR_WEBVIEW2_TARGET_VERSION=L\"${target_version}\")
    target_include_directories(pr_webview_webview2 SYSTEM PRIVATE ${webview2_SOURCE_DIR}/build/native/include)
    target_link_libraries(pr_webview_webview2 PUBLIC user32 ole32 windowscodecs version
        $<BUILD_INTERFACE:${PR_WEBVIEW2_LOADER}>
        $<INSTALL_INTERFACE:$<INSTALL_PREFIX>/${CMAKE_INSTALL_LIBDIR}/WebView2LoaderStatic.lib>)
endif()

# The web view selector, which only programs link.
pr_select(webview INCLUDE select/include SOURCES select/src/webview_select.cpp)

if (PR_DEVELOP)
    pr_module_tests(webview
        tests/test_webview.cpp
        tests/test_webview_c.c
    )
    target_link_libraries(webview_tests PRIVATE prax::webview_select)
endif()
