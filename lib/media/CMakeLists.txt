# Media: the interface, the backends that the build enables, and their selector.
pr_library(media INCLUDE include
    src/media.cpp
    src/media_nal.cpp
    src/media_audio.cpp
    src/media_gpu_picture.cpp
    src/media_gpu_video.cpp
    src/media_h264.cpp
    src/media_segment.cpp
    src/media_source.cpp
    src/media_source_decoder.cpp
    src/media_video.cpp
)
target_link_libraries(pr_media PUBLIC prax::color prax::core prax::geom prax::gpu prax::texture
    PRIVATE prax::core_cpp prax::mime)

# The decoders of the GPUs' own video APIs, on the devices of the lib/gpu backends that the build has.
if (PR_GPU_VULKAN)
    target_sources(pr_media PRIVATE src/media_vulkan_video.cpp)
    target_include_directories(pr_media SYSTEM PRIVATE ${PR_VULKAN_HEADERS})
    target_compile_definitions(pr_media PRIVATE PR_MEDIA_VULKAN_VIDEO=1)
endif()
if (PR_GPU_D3D12)
    target_sources(pr_media PRIVATE src/media_d3d12_video.cpp)
    target_link_libraries(pr_media PRIVATE d3d12)
    target_compile_definitions(pr_media PRIVATE PR_MEDIA_D3D12_VIDEO=1)
endif()

pr_backend(media builtin INCLUDE backends/builtin/include SOURCES backends/builtin/src/media_builtin.cpp
    LINK prax::mime)

pr_backend(media apple INCLUDE backends/apple/include SOURCES backends/apple/src/media_apple.mm
    LINK prax::color prax::mime)
if (TARGET pr_media_apple)
    set_source_files_properties(backends/apple/src/media_apple.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    target_link_libraries(pr_media_apple PUBLIC "-framework AVFoundation" "-framework CoreMedia" "-framework CoreVideo"
        "-framework CoreGraphics" "-framework Foundation" "-framework AudioToolbox" "-framework VideoToolbox"
        "-framework IOSurface" "-framework Metal")
endif()

# The web backend plays a resource in a page's video element, and draws its frames into the canvases of a device's
# textures. It reads a resource's metadata with a codec that its caller provides.
pr_backend(media web INCLUDE backends/web/include SOURCES backends/web/src/media_web.cpp)
if (TARGET pr_media_web)
    pr_js_library(pr_media_web backends/web/src/media_web.js)
endif()

pr_backend(media windows INCLUDE backends/windows/include SOURCES backends/windows/src/media_windows.cpp
    LINK prax::mime mfplat mfreadwrite mfuuid ole32 shlwapi)

# The codec selector, which only programs link.
pr_select(media INCLUDE select/include SOURCES select/src/media_select.cpp)

if (PR_DEVELOP)
    pr_module_tests(media
        tests/test_media.cpp
        tests/test_media_c.c
        tests/test_media_gpu_video.cpp
        tests/test_media_h264.cpp
        tests/test_media_segment.cpp
        tests/test_media_source.cpp
    )
    target_link_libraries(media_tests PRIVATE prax::media_select prax::gpu_memory prax::gpu_select prax::texture)
    # The movie that the codecs' tests decode (tests/media_test_movie.h), and H.264 byte streams that x264 encoded
    # (tests/test_media_h264.cpp).
    pr_resources(media_tests
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/movie.mp4@media/movie.mp4
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/h264/b.h264@h264/b.h264
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/h264/p.h264@h264/p.h264
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/h264/long.h264@h264/long.h264)
    if (TARGET pr_media_builtin)
        target_link_libraries(media_tests PRIVATE prax::media_builtin)
    endif()
    if (TARGET pr_media_apple)
        target_link_libraries(media_tests PRIVATE prax::media_apple)
    endif()
    if (TARGET pr_media_windows)
        target_link_libraries(media_tests PRIVATE prax::media_windows)
    endif()
    if (TARGET pr_media_builtin)
        target_sources(media_tests PRIVATE backends/builtin/tests/test_media_builtin.cpp)
    endif()
    if (TARGET pr_media_apple)
        target_sources(media_tests PRIVATE backends/apple/tests/test_media_apple.mm)
        set_source_files_properties(backends/apple/tests/test_media_apple.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    endif()
    if (TARGET pr_media_windows)
        target_sources(media_tests PRIVATE backends/windows/tests/test_media_windows.cpp)
    endif()
endif()
