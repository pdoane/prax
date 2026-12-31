# Applications: the interface, and the backends that the build turns on.
pr_library(app INCLUDE include
    src/app_application.cpp
    src/app_data.cpp
    src/app_device.cpp
    src/app_display.cpp
    src/app_event.cpp
    src/app_input.cpp
    src/app_keymap.cpp
    src/app_mac_keys.cpp
    src/app_menu.cpp
    src/app_pan.cpp
    src/app_popup.cpp
    src/app_shell.cpp
    src/app_user_preferences.cpp
    src/app_window.cpp
)
target_link_libraries(pr_app PUBLIC prax::core prax::clock prax::color prax::command prax::geom prax::semantic
    prax::surface PRIVATE prax::core_cpp)

# What the backends share: the delivery of a window's callbacks, the events and answers that wait for a callback, the
# displays that they have reported, the reads of the clipboard and of drops that wait for their answer, the content of
# drags, and the regions of a custom title bar.
pr_backend_shared(app shared SOURCES
    backends/shared/src/app_shared_data.cpp
    backends/shared/src/app_shared_delivery.cpp
    backends/shared/src/app_shared_displays.cpp
    backends/shared/src/app_shared_drag.cpp
    backends/shared/src/app_shared_events.cpp
    backends/shared/src/app_shared_title_bar.cpp
    LINK prax::app
)

# The AppKit backend: AppKit's windows and its run loop, on macOS.
set(appkit_sources
    backends/appkit/src/app_appkit.mm
    backends/appkit/src/app_appkit_data.mm
    backends/appkit/src/app_appkit_display.mm
    backends/appkit/src/app_appkit_input.mm
    backends/appkit/src/app_appkit_menu.mm
    backends/appkit/src/app_appkit_shell.mm
    backends/appkit/src/app_appkit_window.mm
)
pr_backend(app appkit SHARED shared INCLUDE backends/appkit/include SOURCES ${appkit_sources})
if (TARGET pr_app_appkit)
    set_source_files_properties(${appkit_sources} PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    target_link_libraries(pr_app_appkit PUBLIC "-framework AppKit" "-framework Carbon" "-framework CoreServices"
                                        "-framework IOKit"
                                        "-framework QuartzCore" "-framework UniformTypeIdentifiers"
                                        "-framework UserNotifications")
endif()

# The UIKit backend: UIKit's scenes and windows, on iOS and iPadOS, tvOS and visionOS.
set(uikit_sources
    backends/uikit/src/app_uikit.mm
    backends/uikit/src/uikit_data.mm
    backends/uikit/src/uikit_device.mm
    backends/uikit/src/uikit_view.mm
)
pr_backend(app uikit SHARED shared INCLUDE backends/uikit/include SOURCES ${uikit_sources})
if (TARGET pr_app_uikit)
    set_source_files_properties(${uikit_sources} PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    target_link_libraries(pr_app_uikit PUBLIC "-framework UIKit" "-framework QuartzCore" "-framework UniformTypeIdentifiers"
                                 "-framework Foundation" "-framework CoreGraphics" "-framework UserNotifications"
                                 "-framework GameController")
    # tvOS has no motion sensors.
    if (NOT PR_TVOS)
        target_link_libraries(pr_app_uikit PUBLIC "-framework CoreMotion")
    endif()
    # visionOS's immersive space is a scene that SwiftUI hosts, and draws through CompositorServices.
    if (PR_VISIONOS)
        target_sources(pr_app_uikit PRIVATE backends/uikit/src/uikit_immersive.mm backends/uikit/src/uikit_immersive.swift)
        set_source_files_properties(backends/uikit/src/uikit_immersive.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
        target_link_libraries(pr_app_uikit PUBLIC "-framework SwiftUI" "-framework CompositorServices")
        target_link_directories(pr_app_uikit PUBLIC ${PR_SWIFT_LINK_DIRECTORIES})
    endif()
endif()

# The Android backend: an activity's window, in Java, and the application's thread, which runs the program's main(). The
# activity finds its native methods in the program's library as it loads it (JNI_OnLoad), so the link keeps them, for a
# program without a window of lib/app's too.
pr_backend(app android SHARED shared INCLUDE backends/android/include SOURCES
    backends/android/src/android_host.cpp
    backends/android/src/android_input.cpp
    backends/android/src/android_lifecycle.cpp
    backends/android/src/android_main.c
    backends/android/src/app_android.cpp
)
if (TARGET pr_app_android)
    target_link_libraries(pr_app_android PUBLIC prax::clock android log)
    target_link_options(pr_app_android INTERFACE LINKER:--undefined=JNI_OnLoad)
    pr_java_sources(pr_app_android
        backends/android/java/org/prax/app/ContentView.java
        backends/android/java/org/prax/app/PraxActivity.java
    )
endif()

# The Win32 backend: Win32 windows and their message loop.
pr_backend(app win32 SHARED shared INCLUDE backends/win32/include SOURCES
    backends/win32/src/app_win32.cpp
    backends/win32/src/app_win32_data.cpp
    backends/win32/src/app_win32_display.cpp
    backends/win32/src/app_win32_input.cpp
    backends/win32/src/app_win32_menu.cpp
    backends/win32/src/app_win32_shell.cpp
    backends/win32/src/app_win32_window.cpp
)
if (TARGET pr_app_win32)
    pr_generated(pr_app_win32 time_zone backends/win32/src/app_win32_time_zones.cpp)
    target_link_libraries(pr_app_win32 PUBLIC user32 gdi32 shell32 shcore imm32 dwmapi dxgi advapi32 ole32 uuid wtsapi32)
endif()

# What the Linux backends share: the application's run and its delivery, the keyboard through xkbcommon, and the shell
# of freedesktop.org.
if (PR_APP_X11 OR PR_APP_WAYLAND)
    pr_pkg_config(PrAppLinux xkbcommon)
endif()
pr_backend_shared(app linux SOURCES
    backends/shared/src/app_shared_linux.cpp
    backends/shared/src/app_shared_xkb.cpp
    backends/shared/src/app_shared_freedesktop.cpp
    LINK prax::app prax::app_shared prax::clock PkgConfig::PrAppLinux
)

# The X11 backend: X11 windows over xcb, with XKB's keyboard, RandR's monitors and Present's pacing.
pr_backend(app x11 SHARED shared linux INCLUDE backends/x11/include SOURCES
    backends/x11/src/app_x11.cpp
    backends/x11/src/app_x11_data.cpp
    backends/x11/src/app_x11_display.cpp
    backends/x11/src/app_x11_input.cpp
    backends/x11/src/app_x11_window.cpp
)
if (TARGET pr_app_x11)
    pr_pkg_config(PrAppX11 xcb xcb-xkb xcb-randr xcb-present xcb-xfixes xcb-shape xcb-xinput xcb-cursor
        xkbcommon-x11)
    target_link_libraries(pr_app_x11 PUBLIC PkgConfig::PrAppX11)
endif()

# The Wayland backend: Wayland surfaces in xdg-shell's roles, decorated by libdecor where the compositor does not, and an
# overlay in wlr-layer-shell's overlay layer where the compositor has it, with the protocols that wayland-scanner
# generates the code of. wlr-layer-shell is wlroots' protocol, not wayland-protocols', so the backend carries its XML.
pr_backend(app wayland SHARED shared linux INCLUDE backends/wayland/include SOURCES
    backends/wayland/src/app_wayland.cpp
    backends/wayland/src/app_wayland_data.cpp
    backends/wayland/src/app_wayland_display.cpp
    backends/wayland/src/app_wayland_input.cpp
    backends/wayland/src/app_wayland_window.cpp
)
if (TARGET pr_app_wayland)
    pr_pkg_config(PrAppWayland wayland-client wayland-cursor libdecor-0)
    target_link_libraries(pr_app_wayland PUBLIC PkgConfig::PrAppWayland)
    pr_wayland_protocols(pr_app_wayland
        stable/xdg-shell/xdg-shell.xml
        stable/viewporter/viewporter.xml
        staging/fractional-scale/fractional-scale-v1.xml
        staging/xdg-activation/xdg-activation-v1.xml
        unstable/pointer-constraints/pointer-constraints-unstable-v1.xml
        unstable/relative-pointer/relative-pointer-unstable-v1.xml
        unstable/xdg-output/xdg-output-unstable-v1.xml
        ${CMAKE_CURRENT_SOURCE_DIR}/backends/wayland/protocols/wlr-layer-shell-unstable-v1.xml
    )
endif()

# The web backend: a web page's canvas and its event loop, through Emscripten's HTML5 API.
pr_backend(app web SHARED shared INCLUDE backends/web/include SOURCES backends/web/src/app_web.cpp)
if (TARGET pr_app_web)
    pr_js_library(pr_app_web backends/web/src/app_web.js)
endif()

# The selector for application backends. Programs link it.
pr_select(app INCLUDE select/include SOURCES select/src/app_select.cpp)

if (PR_DEVELOP)
    pr_module_tests(app
        tests/test_app.cpp
        tests/test_app_c.c
        tests/test_app_keymap.cpp
        tests/test_app_menu.cpp
        tests/test_app_pan.cpp
        tests/test_app_popup.cpp
    )
    target_link_libraries(app_tests PRIVATE prax::command prax::surface)
    if (TARGET pr_app_shared)
        target_link_libraries(app_tests PRIVATE prax::app_shared)
        target_sources(app_tests PRIVATE
            backends/shared/tests/test_app_shared_data.cpp
            backends/shared/tests/test_app_shared_delivery.cpp
            backends/shared/tests/test_app_shared_displays.cpp
            backends/shared/tests/test_app_shared_events.cpp
            backends/shared/tests/test_app_shared_title_bar.cpp
        )
    endif()
    # The lifecycle's state machine needs no platform, so every host's tests drive it.
    target_sources(app_tests PRIVATE backends/android/tests/test_app_android_lifecycle.cpp)
    if (TARGET pr_app_android)
        target_link_libraries(app_tests PRIVATE prax::app_android)
        target_sources(app_tests PRIVATE backends/android/tests/test_app_android_input.cpp)
    else()
        target_sources(app_tests PRIVATE backends/android/src/android_lifecycle.cpp)
    endif()
    if (TARGET pr_app_appkit)
        target_link_libraries(app_tests PRIVATE prax::app_appkit)
        target_sources(app_tests PRIVATE backends/appkit/tests/test_app_appkit_window.mm)
        set_source_files_properties(backends/appkit/tests/test_app_appkit_window.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    endif()
endif()
