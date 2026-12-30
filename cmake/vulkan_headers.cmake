# Defines pr_vulkan_headers, the Vulkan API's headers that lib/gpu's Vulkan backend is built against: those that the
# system or its SDK installs, such as a Linux distribution's, the Android NDK's or the Vulkan SDK's on macOS. Windows has
# no place for them, so the build fetches them there, and wherever none are installed or they are too old.
#
# The headers need not match the loader or the drivers, which the backend finds and asks for their versions at run time.

# The oldest headers that declare all that the backend uses, the last of which is AV1 decoding.
set(PR_VULKAN_HEADERS_MINIMUM 1.3.277)

add_library(pr_vulkan_headers INTERFACE)

if (NOT WIN32)
    find_path(PR_VULKAN_INCLUDE_DIR vulkan/vulkan_core.h DOC "The directory of the installed Vulkan headers")
    mark_as_advanced(PR_VULKAN_INCLUDE_DIR)
endif()
set(installed 0)
if (PR_VULKAN_INCLUDE_DIR)
    file(STRINGS "${PR_VULKAN_INCLUDE_DIR}/vulkan/vulkan_core.h" lines REGEX "^#define VK_HEADER_VERSION")
    if (lines MATCHES "VK_HEADER_VERSION ([0-9]+)")
        set(patch ${CMAKE_MATCH_1})
        if (lines MATCHES "VK_MAKE_API_VERSION\\(0, ([0-9]+), ([0-9]+), VK_HEADER_VERSION\\)")
            set(installed ${CMAKE_MATCH_1}.${CMAKE_MATCH_2}.${patch})
        endif()
    endif()
endif()

if (installed VERSION_GREATER_EQUAL PR_VULKAN_HEADERS_MINIMUM)
    message(STATUS "Vulkan headers: ${installed} in ${PR_VULKAN_INCLUDE_DIR}")
    target_include_directories(pr_vulkan_headers SYSTEM INTERFACE "${PR_VULKAN_INCLUDE_DIR}")
else()
    pr_dependency_available(vulkan_headers)
    message(STATUS "Vulkan headers: fetched")
    if (APPLE)
        # Apple's compiler searches /usr/local/include before the directories of -isystem, and so would find an SDK's
        # older headers there first. The prefixes keep the headers' warnings out, as -isystem does.
        target_include_directories(pr_vulkan_headers INTERFACE "${vulkan_headers_SOURCE_DIR}/include")
        target_compile_options(pr_vulkan_headers INTERFACE --system-header-prefix=vulkan/ --system-header-prefix=vk_video/)
    else()
        target_include_directories(pr_vulkan_headers SYSTEM INTERFACE "${vulkan_headers_SOURCE_DIR}/include")
    endif()
endif()
