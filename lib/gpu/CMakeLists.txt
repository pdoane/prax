# GPUs: the interface, and the backends that the build enables, each a separate library.
pr_library(gpu INCLUDE include
    src/gpu.cpp
    src/gpu_video.cpp
    src/gpu_backend.cpp
    src/gpu_graph.cpp
)
pr_generated(pr_gpu gpu)
target_link_libraries(pr_gpu PUBLIC prax::core prax::geom prax::color prax::surface prax::task PRIVATE prax::core_cpp)
# The table of a web page's canvases that PrGpuCanvas indexes, which the backends of several modules share.
if (EMSCRIPTEN)
    pr_js_library(pr_gpu src/gpu_canvas.js)
endif()

# Code shared by Prax's device backends, which other implementations need not use: common device state, tracking of the
# resource ranges that commands touch, uploads, and mipmap generation.
pr_backend_shared(gpu shared SOURCES
    backends/shared/src/gpu_shared_device.cpp
    backends/shared/src/gpu_shared_ranges.cpp
    backends/shared/src/gpu_shared_upload.cpp
    LINK PUBLIC prax::gpu
)
# The Metal backends keep Objective-C objects in plain structures, with manual reference counting. A swap chain
# presents to an AppKit view on macOS, to a UIKit view on UIKit platforms, and to an immersive session's compositor on
# visionOS.
set(metal_shared_sources backends/shared/src/gpu_shared_metal.mm)
set(metal_shared_links "-framework Metal" "-framework QuartzCore" "-framework CoreVideo" "-framework IOSurface"
                       "-framework Foundation" "-framework CoreFoundation" "-framework CoreGraphics")
if (PR_MACOS)
    list(APPEND metal_shared_links "-framework AppKit")
elseif (PR_UIKIT)
    list(APPEND metal_shared_links "-framework UIKit")
endif()
if (PR_VISIONOS)
    list(APPEND metal_shared_sources backends/shared/src/gpu_shared_metal_compositor.mm)
    list(APPEND metal_shared_links "-framework CompositorServices")
endif()
set_source_files_properties(${metal_shared_sources} PROPERTIES COMPILE_OPTIONS -fno-objc-arc)
pr_backend_shared(gpu metal_shared SOURCES ${metal_shared_sources}
    LINK prax::gpu prax::gpu_shared ${metal_shared_links})
pr_backend(gpu metal SHARED shared metal_shared INCLUDE backends/metal/include SOURCES backends/metal/src/gpu_metal.mm)
set_source_files_properties(backends/metal/src/gpu_metal.mm PROPERTIES COMPILE_OPTIONS -fno-objc-arc)
pr_backend(gpu metal4 SHARED shared metal_shared INCLUDE backends/metal4/include SOURCES backends/metal4/src/gpu_metal4.mm)
# Metal 4 is newer than the oldest system that Prax runs on, and its backend asks once, for all that it calls.
set_source_files_properties(backends/metal4/src/gpu_metal4.mm PROPERTIES
    COMPILE_OPTIONS "-fno-objc-arc;-Wno-unguarded-availability-new")
# The Metal backends' headers use Metal's types, so a program that links one also links Metal.
foreach (metal pr_gpu_metal pr_gpu_metal4)
    if (TARGET ${metal})
        target_link_libraries(${metal} PUBLIC ${metal_shared_links})
    endif()
endforeach()

# The Vulkan backend builds against the Vulkan API's headers, and loads the system's Vulkan loader at run time.
pr_backend(gpu vulkan SHARED shared INCLUDE backends/vulkan/include SOURCES
    backends/vulkan/src/gpu_vulkan.cpp
    backends/vulkan/src/vulkan_commands.cpp
    backends/vulkan/src/vulkan_features.cpp
    backends/vulkan/src/vulkan_memory.cpp
    backends/vulkan/src/vulkan_pipeline.cpp
    backends/vulkan/src/vulkan_pipeline_cache.cpp
    backends/vulkan/src/vulkan_platform.cpp
    backends/vulkan/src/vulkan_resources.cpp
    backends/vulkan/src/vulkan_swap_chain.cpp
    backends/vulkan/src/vulkan_video.cpp
)
if (TARGET pr_gpu_vulkan)
    pr_generated(pr_gpu_vulkan vulkan backends/vulkan/src/vulkan_extensions.cpp)
    if (APPLE)
        target_sources(pr_gpu_vulkan PRIVATE backends/vulkan/src/vulkan_platform_apple.mm)
        set_source_files_properties(backends/vulkan/src/vulkan_platform_apple.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
        target_link_libraries(pr_gpu_vulkan PRIVATE "-framework QuartzCore" "-framework Foundation")
    endif()
    target_link_libraries(pr_gpu_vulkan PRIVATE $<BUILD_LOCAL_INTERFACE:pr_vulkan_headers>)
    if ("spirv" IN_LIST PR_SHADER_TARGETS)
        target_compile_definitions(pr_gpu_vulkan PRIVATE PR_GPU_HAS_SPIRV)
    endif()
    if ("spirv_local_read" IN_LIST PR_SHADER_TARGETS)
        target_compile_definitions(pr_gpu_vulkan PRIVATE PR_GPU_HAS_SPIRV_LOCAL_READ)
    endif()
    target_link_libraries(pr_gpu_vulkan PRIVATE ${CMAKE_DL_LIBS})
    if (PR_ANDROID)
        target_link_libraries(pr_gpu_vulkan PRIVATE log)
    endif()
endif()

# The Direct3D backends share DXGI's formats, adapters and swap chains, which show a transparent swap chain with
# DirectComposition.
pr_backend_shared(gpu dxgi_shared SOURCES backends/shared/src/gpu_shared_dxgi.cpp
    LINK prax::gpu prax::gpu_shared dcomp dxgi)
pr_backend(gpu d3d12 SHARED shared dxgi_shared INCLUDE backends/d3d12/include SOURCES backends/d3d12/src/gpu_d3d12.cpp
    backends/d3d12/src/gpu_d3d12_video.cpp)
if (TARGET pr_gpu_d3d12)
    target_link_libraries(pr_gpu_d3d12 PUBLIC d3d12 dxgi dxguid)
endif()
pr_backend(gpu d3d11 SHARED shared dxgi_shared INCLUDE backends/d3d11/include SOURCES backends/d3d11/src/gpu_d3d11.cpp)
if (TARGET pr_gpu_d3d11)
    target_link_libraries(pr_gpu_d3d11 PUBLIC d3d11 dxgi dxguid)
endif()

# The memory devices: the memory backend, which presents nothing, and the Canvas 2D backend, whose textures are also a
# web page's canvases and which builds only for the web. Both backends create the same device.
pr_backend_shared(gpu memory_shared SOURCES backends/shared/src/gpu_shared_memory.cpp
    LINK prax::color prax::gpu prax::gpu_shared)
pr_backend(gpu memory SHARED shared memory_shared INCLUDE backends/memory/include SOURCES backends/memory/src/gpu_memory.cpp)
pr_backend(gpu canvas2d SHARED shared memory_shared INCLUDE backends/canvas2d/include SOURCES
    backends/canvas2d/src/gpu_canvas2d.cpp LINK prax::surface)
if (TARGET pr_gpu_canvas2d)
    pr_js_library(pr_gpu_canvas2d backends/canvas2d/src/gpu_canvas2d.js)
endif()

# The WebGPU backend runs on the page's WebGPU through a library of its own, which decodes each command buffer's
# commands.
pr_backend(gpu webgpu SHARED shared INCLUDE backends/webgpu/include SOURCES backends/webgpu/src/gpu_webgpu.cpp LINK prax::surface)
if (TARGET pr_gpu_webgpu)
    pr_js_library(pr_gpu_webgpu backends/webgpu/src/gpu_webgpu.js)
endif()

if (TARGET pr_gpu_shared)
    pr_slang(pr_gpu_shared backends/shared/src/gpu_shared_mipmaps.slang VARIABLE kGpuSharedMipmapShaders)
endif()

# The selector for device backends. Programs link it.
pr_select(gpu INCLUDE select/include SOURCES select/src/gpu_select.cpp)

if (PR_DEVELOP)
    pr_module_tests(gpu
        tests/test_gpu.cpp
        tests/test_gpu_formats.cpp
        tests/test_gpu_graph.cpp
        tests/test_gpu_passes.cpp
        tests/test_gpu_stress.cpp
        tests/test_gpu_video.cpp
        tests/test_gpu_c.c
    )
    target_link_libraries(gpu_tests PRIVATE prax::gpu_select prax::surface prax::task)
    target_link_libraries(gpu_tests PRIVATE prax::task_select)
    if (TARGET pr_gpu_canvas2d)
        target_link_libraries(gpu_tests PRIVATE prax::gpu_canvas2d)
    endif()
    if (TARGET pr_gpu_d3d11)
        target_link_libraries(gpu_tests PRIVATE prax::gpu_d3d11)
    endif()
    if (TARGET pr_gpu_d3d12)
        target_link_libraries(gpu_tests PRIVATE prax::gpu_d3d12)
    endif()
    if (TARGET pr_gpu_memory)
        target_link_libraries(gpu_tests PRIVATE prax::gpu_memory)
    endif()
    if (TARGET pr_gpu_metal)
        target_link_libraries(gpu_tests PRIVATE prax::gpu_metal)
    endif()
    if (TARGET pr_gpu_metal OR TARGET pr_gpu_metal4)
        # The tests make IOSurfaces of pictures for the Metal devices to adopt.
        target_link_libraries(gpu_tests PRIVATE "-framework CoreVideo" "-framework IOSurface")
    endif()
    if (TARGET pr_gpu_metal4)
        target_link_libraries(gpu_tests PRIVATE prax::gpu_metal4)
    endif()
    if (TARGET pr_gpu_vulkan)
        target_link_libraries(gpu_tests PRIVATE prax::gpu_vulkan)
    endif()
    if (TARGET pr_gpu_shared)
        target_sources(gpu_tests PRIVATE backends/shared/tests/test_gpu_shared_ranges.cpp)
        target_link_libraries(gpu_tests PRIVATE prax::gpu_shared)
    endif()
    pr_slang(gpu_tests tests/test_gpu.slang VARIABLE kTestGpuShaders)
    pr_slang(gpu_tests tests/test_gpu_passes.slang VARIABLE kTestGpuPassShaders)
    # Each backend's own tests, which record into the application's command buffers and passes with the same shaders.
    pr_slang(gpu_tests tests/test_gpu_native.slang VARIABLE kTestGpuNativeShaders)
    if (TARGET pr_gpu_metal OR TARGET pr_gpu_metal4)
        target_sources(gpu_tests PRIVATE backends/shared/tests/test_gpu_shared_iosurface.mm)
        pr_slang(gpu_tests tests/test_gpu_native.slang VARIABLE kTestGpuNativeSourceShaders METAL_SOURCE)
    endif()
    if (WIN32 AND (TARGET pr_gpu_d3d11 OR TARGET pr_gpu_d3d12 OR TARGET pr_gpu_vulkan))
        target_sources(gpu_tests PRIVATE backends/shared/tests/test_gpu_shared_win32_handle.cpp)
        # The tests make Direct3D 11 textures for the devices to adopt.
        target_link_libraries(gpu_tests PRIVATE d3d11 dxgi)
    endif()
    if (TARGET pr_gpu_metal)
        target_sources(gpu_tests PRIVATE backends/metal/tests/test_gpu_metal.mm)
        set_source_files_properties(backends/metal/tests/test_gpu_metal.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    endif()
    if (TARGET pr_gpu_metal4)
        target_sources(gpu_tests PRIVATE backends/metal4/tests/test_gpu_metal4.mm)
        # Its tests run on devices of the backend's, which only a system with Metal 4 creates.
        set_source_files_properties(backends/metal4/tests/test_gpu_metal4.mm PROPERTIES
            COMPILE_OPTIONS "-fobjc-arc;-Wno-unguarded-availability-new")
    endif()
    if (TARGET pr_gpu_vulkan)
        target_sources(gpu_tests PRIVATE backends/vulkan/tests/test_gpu_vulkan.cpp
                                         backends/vulkan/tests/test_gpu_vulkan_extensions.cpp
                                         backends/vulkan/tests/test_gpu_vulkan_memory.cpp
                                         backends/vulkan/tests/test_gpu_vulkan_pipeline_cache.cpp)
        if (APPLE)
            target_sources(gpu_tests PRIVATE backends/vulkan/tests/test_gpu_vulkan_apple.mm)
            set_source_files_properties(backends/vulkan/tests/test_gpu_vulkan_apple.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
        endif()
        target_link_libraries(gpu_tests PRIVATE $<BUILD_LOCAL_INTERFACE:pr_vulkan_headers> prax::file harness_files)
    endif()
    if (TARGET pr_gpu_d3d12)
        target_sources(gpu_tests PRIVATE backends/d3d12/tests/test_gpu_d3d12.cpp)
    endif()
    if (TARGET pr_gpu_d3d11)
        target_sources(gpu_tests PRIVATE backends/d3d11/tests/test_gpu_d3d11.cpp)
    endif()
    if (TARGET pr_gpu_memory)
        target_sources(gpu_tests PRIVATE backends/memory/tests/test_gpu_memory.cpp)
    endif()
    if (TARGET pr_gpu_canvas2d)
        target_sources(gpu_tests PRIVATE backends/canvas2d/tests/test_gpu_canvas2d.cpp)
    endif()
    # On the web, the same tests run again in a page, where they reach the page's WebGPU.
    if (TARGET pr_gpu_webgpu)
        pr_page_tests(gpu tests/test_gpu.cpp tests/test_gpu_formats.cpp tests/test_gpu_graph.cpp tests/test_gpu_passes.cpp
            tests/test_gpu_c.c tests/test_gpu_surface_page.cpp)
        target_link_libraries(gpu_page_tests PRIVATE prax::gpu_select prax::task prax::task_select)
        # The shaders that gpu_tests compiles, which a target of the same directory shares.
        target_sources(gpu_page_tests PRIVATE ${PROJECT_BINARY_DIR}/slang/gpu/tests/kTestGpuShaders.h
                                              ${PROJECT_BINARY_DIR}/slang/gpu/tests/kTestGpuPassShaders.h)
        target_include_directories(gpu_page_tests PRIVATE ${PROJECT_BINARY_DIR}/slang)
    endif()
endif()
