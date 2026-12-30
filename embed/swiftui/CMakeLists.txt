# A SwiftUI application, on macOS, iOS, tvOS and visionOS.
if (CMAKE_SYSTEM_NAME STREQUAL "iOS")
    set(EMBED_DEVICE_FAMILIES "<integer>1</integer><integer>2</integer>")
elseif (CMAKE_SYSTEM_NAME STREQUAL "tvOS")
    set(EMBED_DEVICE_FAMILIES "<integer>3</integer>")
elseif (CMAKE_SYSTEM_NAME STREQUAL "visionOS")
    set(EMBED_DEVICE_FAMILIES "<integer>7</integer>")
endif()

add_executable(embed_swiftui EmbedApp.swift ImmersiveSpace.swift PraxView.swift)
target_compile_options(embed_swiftui PRIVATE -parse-as-library
    "SHELL:-import-objc-header ${CMAKE_CURRENT_SOURCE_DIR}/bridge.h")
target_link_libraries(embed_swiftui PRIVATE embed_view)
if (CMAKE_SYSTEM_NAME STREQUAL "visionOS")
    add_library(embed_immersive STATIC immersive.cpp)
    pr_slang(embed_immersive immersive.slang VARIABLE kImmersiveShaders)
    target_include_directories(embed_immersive PRIVATE ${PRAX_ROOT})
    target_link_libraries(embed_immersive PRIVATE prax::clock prax::clock_select prax::core_cpp prax::geom prax::gpu
                                                  prax::gpu_select prax::surface prax::surface_select)
    target_link_libraries(embed_swiftui PRIVATE embed_immersive)
endif()
# swiftc links through clang, which takes the SDK of a cross build as its sysroot only when told.
if (CMAKE_OSX_SYSROOT)
    target_link_options(embed_swiftui PRIVATE "SHELL:-Xclang-linker -isysroot -Xclang-linker ${CMAKE_OSX_SYSROOT}")
endif()
set_target_properties(embed_swiftui PROPERTIES
    MACOSX_BUNDLE TRUE
    MACOSX_BUNDLE_GUI_IDENTIFIER org.prax.embed_swiftui
    MACOSX_BUNDLE_BUNDLE_NAME embed_swiftui)
if (NOT CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    set_target_properties(embed_swiftui PROPERTIES
        MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in)
endif()
# The simulator installs a bundle that is signed whole.
if (NOT CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    add_custom_command(TARGET embed_swiftui POST_BUILD
        COMMAND codesign --force --sign - $<TARGET_BUNDLE_DIR:embed_swiftui> VERBATIM)
endif()
