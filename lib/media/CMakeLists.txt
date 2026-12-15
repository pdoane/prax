# Media: the interface, the backends that the build enables, and their selector.
pr_library(media INCLUDE include
    src/media.cpp
    src/media_nal.cpp
    src/media_audio.cpp
    src/media_frames.cpp
    src/media_frames_decoder.cpp
    src/media_picture.cpp
    src/media_gpu_video.cpp
    src/media_h264.cpp
    src/media_h265.cpp
    src/media_movie.cpp
    src/media_segment.cpp
    src/media_source.cpp
    src/media_tracks.cpp
    src/media_video.cpp
)
target_link_libraries(pr_media PUBLIC prax::color prax::core prax::geom prax::gpu prax::texture
    PRIVATE prax::av1 prax::core_cpp prax::isobmff prax::mime)

pr_backend(media builtin INCLUDE backends/builtin/include SOURCES backends/builtin/src/media_builtin.cpp
    LINK prax::isobmff prax::mime)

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
    LINK prax::gpu prax::mime d3d11 dxgi mfplat mfreadwrite mfuuid ole32 shlwapi wmcodecdspuuid)

# The codec selector, which only programs link.
pr_select(media INCLUDE select/include SOURCES select/src/media_select.cpp)

if (PR_DEVELOP)
    pr_module_tests(media
        tests/test_media.cpp
        tests/test_media_c.c
        tests/test_media_formats.cpp
        tests/test_media_frames_decoder.cpp
        tests/test_media_gpu_video.cpp
        tests/test_media_h264.cpp
        tests/test_media_h265.cpp
        tests/test_media_movie.cpp
        tests/test_media_segment.cpp
        tests/test_media_source.cpp
    )
    target_link_libraries(media_tests PRIVATE prax::media_select prax::gpu_memory prax::gpu_select prax::texture)
    target_link_libraries(media_tests PRIVATE harness_resources prax::resource)
    # The movie that the codecs' tests decode (tests/media_test_movie.h), H.264 byte streams that x264 encoded, and
    # MP4 files of them (tests/test_media_h264.cpp, test_media_movie.cpp).
    pr_resources(media_tests
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/movie.mp4@media/movie.mp4
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/h264/b.h264@h264/b.h264
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/h264/p.h264@h264/p.h264
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/h264/long.h264@h264/long.h264
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/h264/resize.h264@h264/resize.h264
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/h265/x265.h265@h265/x265.h265
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/h265/vt.h265@h265/vt.h265
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/h265/resize.h265@h265/resize.h265
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/mp4/progressive.mp4@mp4/progressive.mp4
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/mp4/fragmented.mp4@mp4/fragmented.mp4
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/mp4/hevc.mp4@mp4/hevc.mp4
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/mp4/hevc10.mp4@mp4/hevc10.mp4
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/mp4/av1.mp4@mp4/av1.mp4
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/mp4/av110.mp4@mp4/av110.mp4
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/mp4/vp9.mp4@mp4/vp9.mp4
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/mp4/vp910.mp4@mp4/vp910.mp4)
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
