// The Vulkan backend's use of the operating system: the loader that it opens, the environment that configures it, the
// standard error, or Android's log, that validation writes to, and the native surfaces that it presents to.

#include "gpu/backends/vulkan/src/vulkan_platform.h"

#include "pr/alloc.h"
#include "pr/environment.h"
#include "pr/raw_string.h"
#if defined(_WIN32)
#include "pr/windows_string.h"
#endif

#if defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan_win32.h>
#else
#include <dlfcn.h>
#include <sys/stat.h>
#endif
#if defined(__APPLE__)
#define VK_USE_PLATFORM_METAL_EXT
#include <vulkan/vulkan_metal.h>
#endif
#if defined(__linux__) && !defined(__ANDROID__)
// The surfaces of Wayland and of X11, by xcb. vulkan_xcb.h names xcb's types, which are declared here so that the
// backend needs none of xcb's headers.
struct xcb_connection_t;
using xcb_window_t = uint32_t;
using xcb_visualid_t = uint32_t;
#include <vulkan/vulkan_wayland.h>
#include <vulkan/vulkan_xcb.h>
#endif
#if defined(__ANDROID__)
#include <android/log.h>
#include <vulkan/vulkan_android.h>
#endif
#include <stdio.h>
#include <stdlib.h>

namespace pr_impl {

void* PR_NULLABLE vulkanLoaderOpen(PFN_vkGetInstanceProcAddr PR_NULLABLE* PR_NONNULL getInstanceProcAddr) {
    *getInstanceProcAddr = nullptr;
#if defined(_WIN32)
    HMODULE module = LoadLibraryA("vulkan-1.dll");
    if (module == nullptr)
        return nullptr;
    *getInstanceProcAddr =
        reinterpret_cast<PFN_vkGetInstanceProcAddr>(reinterpret_cast<void*>(GetProcAddress(module, "vkGetInstanceProcAddr")));
    if (*getInstanceProcAddr == nullptr) {
        FreeLibrary(module);
        return nullptr;
    }
    return module;
#else
#if defined(__APPLE__)
    // The loader finds the system's drivers, such as KosmicKrisp. The candidates are, in order, the application's own
    // loader, the one that the environment's library paths find, and the ones that the Vulkan SDK and Homebrew install.
    // dyld does not search the directories of the last two by default. The backend does not enumerate portability
    // drivers, so the loader does not list MoltenVK.
    const char* names[] = {
        "@rpath/libvulkan.1.dylib", "libvulkan.1.dylib", "/usr/local/lib/libvulkan.1.dylib",
        "/opt/homebrew/lib/libvulkan.1.dylib",
    };
#else
    const char* names[] = {"libvulkan.so.1", "libvulkan.so"};
#endif
    for (const char* name : names) {
        void* module = dlopen(name, RTLD_NOW | RTLD_LOCAL);
        if (module == nullptr)
            continue;
        *getInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(module, "vkGetInstanceProcAddr"));
        if (*getInstanceProcAddr != nullptr)
            return module;
        dlclose(module);
    }
    return nullptr;
#endif
}

void vulkanLoaderClose(void* PR_NULLABLE loader) {
    if (loader == nullptr)
        return;
#if defined(_WIN32)
    FreeLibrary(static_cast<HMODULE>(loader));
#else
    dlclose(loader);
#endif
}

int32_t vulkanEnvironment(const char* name, int32_t fallback) {
    char value[16];
#if defined(_WIN32)
    DWORD length = GetEnvironmentVariableA(name, value, sizeof(value));
    if (length == 0 || length >= sizeof(value))
        return fallback;
#else
    const char* found = getenv(name);
    if (found == nullptr)
        return fallback;
    size_t length = 0;
    while (found[length] != '\0' && length + 1 < sizeof(value)) {
        value[length] = found[length];
        ++length;
    }
    value[length] = '\0';
#endif
    char* end = nullptr;
    long parsed = strtol(value, &end, 10);
    return end != value && *end == '\0' ? int32_t(parsed) : fallback;
}

VulkanExtensionFlags vulkanEnvironmentExtensions(const char* name) {
#if defined(_WIN32)
    char value[1024];
    DWORD length = GetEnvironmentVariableA(name, value, sizeof(value));
    if (length == 0 || length >= sizeof(value))
        return 0;
#else
    const char* value = getenv(name);
    if (value == nullptr)
        return 0;
#endif
    VulkanExtensionFlags extensions = 0;
    PrStringView rest(value);
    while (rest.size != 0) {
        size_t size = 0;
        while (size < rest.size && rest.data[size] != ',')
            ++size;
        VulkanExtension extension = vulkanExtensionNamed(PrStringView{rest.data, size});
        if (extension != VulkanExtension_Count)
            extensions |= vulkanExtensionFlag(extension);
        size_t next = size < rest.size ? size + 1 : size;
        rest = PrStringView{rest.data + next, rest.size - next};
    }
    return extensions;
}

PrRawString vulkanPipelineCachePath(PrStringView given) {
    PrRawString path = prEnvironmentVariable("PR_VULKAN_PIPELINE_CACHE");
    if (!prRawStringIsEmpty(&path))
        return path;
    if (given.data != nullptr)
        return prRawStringCopy(given);
#if defined(__ANDROID__)
    // The user's cache directory, as lib/file finds it.
    path = prEnvironmentVariable("XDG_CACHE_HOME");
    if (prRawStringIsEmpty(&path)) {
        path = prEnvironmentVariable("HOME");
        if (prRawStringIsEmpty(&path))
            return path;
        prRawStringAppend(&path, "/.cache");
    }
    prRawStringAppend(&path, "/prax-vulkan-pipelines");
#endif
    return path;
}

namespace {

// Opens the file at `path`, to write it from its start or else to read it, or returns null.
FILE* PR_NULLABLE openFile(PrStringView path, bool write) {
#if defined(_WIN32)
    wchar_t* wide = prWindowsWidenCopy(path, nullptr);
    FILE* file = nullptr;
    if (wide == nullptr || _wfopen_s(&file, wide, write ? L"wb" : L"rb") != 0)
        file = nullptr;
    prMemoryFree(wide);
    return file;
#else
    char* terminated = static_cast<char*>(prMemoryAlloc(path.size + 1));
    prMemCopy(terminated, path.data, path.size);
    terminated[path.size] = '\0';
    FILE* file = fopen(terminated, write ? "wb" : "rb");
    prMemoryFree(terminated);
    return file;
#endif
}

// Creates the directory that holds `path`, if it is missing and the one above it is not.
void createDirectoryOf(PrStringView path) {
    size_t size = path.size;
    while (size != 0 && path.data[size - 1] != '/' && path.data[size - 1] != '\\')
        --size;
    if (size <= 1)
        return;
#if defined(_WIN32)
    wchar_t* wide = prWindowsWidenCopy(PrStringView{path.data, size - 1}, nullptr);
    if (wide != nullptr)
        CreateDirectoryW(wide, nullptr);
    prMemoryFree(wide);
#else
    char* directory = static_cast<char*>(prMemoryAlloc(size));
    prMemCopy(directory, path.data, size - 1);
    directory[size - 1] = '\0';
    mkdir(directory, 0777);
    prMemoryFree(directory);
#endif
}

// Gives the file at `from` the name `to`, in place of a file that has it.
bool renameFile(const PrRawString& from, PrStringView to) {
#if defined(_WIN32)
    wchar_t* wideFrom = prWindowsWidenCopy(prRawStringView(&from), nullptr);
    wchar_t* wideTo = prWindowsWidenCopy(to, nullptr);
    bool renamed = wideFrom != nullptr && wideTo != nullptr && MoveFileExW(wideFrom, wideTo, MOVEFILE_REPLACE_EXISTING);
    prMemoryFree(wideFrom);
    prMemoryFree(wideTo);
    return renamed;
#else
    PrStringView view = prRawStringView(&from);
    char* names = static_cast<char*>(prMemoryAlloc(view.size + to.size + 2));
    prMemCopy(names, view.data, view.size);
    names[view.size] = '\0';
    char* target = names + view.size + 1;
    prMemCopy(target, to.data, to.size);
    target[to.size] = '\0';
    bool renamed = rename(names, target) == 0;
    prMemoryFree(names);
    return renamed;
#endif
}

} // namespace

bool vulkanFileRead(PrStringView path, RawArray<uint8_t>* out) {
    FILE* file = openFile(path, false);
    if (file == nullptr)
        return false;
    uint8_t part[4096];
    for (size_t size = fread(part, 1, sizeof(part), file); size != 0; size = fread(part, 1, sizeof(part), file)) {
        uint32_t at = out->count;
        out->resize(at + uint32_t(size));
        prMemCopy(out->data + at, part, size);
    }
    bool read = ferror(file) == 0;
    fclose(file);
    return read;
}

bool vulkanFileReplace(PrStringView path, PrByteView data) {
    // Two processes may write the file at once, each its own copy first.
    PrRawString partial = prRawStringCopy(path);
    char suffix[24];
    int length = snprintf(suffix, sizeof(suffix), ".%u", unsigned(prEnvironmentProcessId()));
    prRawStringAppend(&partial, PrStringView{suffix, size_t(length)});
    createDirectoryOf(path);
    FILE* file = openFile(prRawStringView(&partial), true);
    bool written = false;
    if (file != nullptr) {
        written = fwrite(data.data, 1, data.size, file) == data.size;
        written = fclose(file) == 0 && written;
        written = written && renameFile(partial, path);
    }
    prRawStringReset(&partial);
    return written;
}

void vulkanLog(const char* prefix, const char* text) {
#if defined(__ANDROID__)
    // An activity's standard error goes nowhere.
    __android_log_print(ANDROID_LOG_WARN, "prax", "%s%s", prefix, text);
#endif
    fprintf(stderr, "%s%s\n", prefix, text);
}

void vulkanLogStall(uint64_t reached, uint64_t fence, uint32_t seconds) {
    char text[128];
    snprintf(text, sizeof(text), "the timeline is at %llu, and fence %llu is not reached after %u seconds",
        static_cast<unsigned long long>(reached), static_cast<unsigned long long>(fence), seconds);
    vulkanLog("vulkan: ", text);
}

VulkanExtensionFlags vulkanSurfaceExtensions(void) {
#if defined(_WIN32)
    return vulkanExtensionFlag(VulkanExtension_KHR_win32_surface);
#elif defined(__APPLE__)
    return vulkanExtensionFlag(VulkanExtension_EXT_metal_surface);
#elif defined(__linux__) && !defined(__ANDROID__)
    return vulkanExtensionFlag(VulkanExtension_KHR_wayland_surface) |
        vulkanExtensionFlag(VulkanExtension_KHR_xcb_surface);
#elif defined(__ANDROID__)
    return vulkanExtensionFlag(VulkanExtension_KHR_android_surface);
#else
    return 0;
#endif
}

VkResult vulkanSurfaceCreate(VulkanDevice* d, const PrSurface* surface, const PrGpuSwapChainDesc* desc,
        VkSurfaceKHR PR_NULLABLE* PR_NONNULL out) {
    *out = VK_NULL_HANDLE;
#if defined(_WIN32)
    (void)desc;
    if (surface->kind != PrSurfaceKind_Hwnd)
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    PFN_vkCreateWin32SurfaceKHR create = reinterpret_cast<PFN_vkCreateWin32SurfaceKHR>(
        d->vk.GetInstanceProcAddr(d->instance, "vkCreateWin32SurfaceKHR"));
    if (create == nullptr)
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkWin32SurfaceCreateInfoKHR info{};
    info.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
    info.hinstance = GetModuleHandleA(nullptr);
    info.hwnd = static_cast<HWND>(surface->handle);
    return create(d->instance, &info, nullptr, out);
#elif defined(__APPLE__)
    if (surface->kind != PrSurfaceKind_NsView)
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    PFN_vkCreateMetalSurfaceEXT create = reinterpret_cast<PFN_vkCreateMetalSurfaceEXT>(
        d->vk.GetInstanceProcAddr(d->instance, "vkCreateMetalSurfaceEXT"));
    if (create == nullptr)
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkMetalSurfaceCreateInfoEXT info{};
    info.sType = VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT;
    info.pLayer = static_cast<const CAMetalLayer*>(vulkanMetalLayer(surface->handle, desc->anchor));
    return create(d->instance, &info, nullptr, out);
#elif defined(__linux__) && !defined(__ANDROID__)
    (void)desc;
    if (surface->kind == PrSurfaceKind_Xcb) {
        PFN_vkCreateXcbSurfaceKHR create = reinterpret_cast<PFN_vkCreateXcbSurfaceKHR>(
            d->vk.GetInstanceProcAddr(d->instance, "vkCreateXcbSurfaceKHR"));
        if (create == nullptr)
            return VK_ERROR_EXTENSION_NOT_PRESENT;
        const PrSurfaceXcb* xcb = static_cast<const PrSurfaceXcb*>(surface->handle);
        VkXcbSurfaceCreateInfoKHR info{};
        info.sType = VK_STRUCTURE_TYPE_XCB_SURFACE_CREATE_INFO_KHR;
        info.connection = static_cast<xcb_connection_t*>(xcb->connection);
        info.window = xcb->window;
        return create(d->instance, &info, nullptr, out);
    }
    if (surface->kind == PrSurfaceKind_Wayland) {
        PFN_vkCreateWaylandSurfaceKHR create = reinterpret_cast<PFN_vkCreateWaylandSurfaceKHR>(
            d->vk.GetInstanceProcAddr(d->instance, "vkCreateWaylandSurfaceKHR"));
        if (create == nullptr)
            return VK_ERROR_EXTENSION_NOT_PRESENT;
        const PrSurfaceWayland* wayland = static_cast<const PrSurfaceWayland*>(surface->handle);
        VkWaylandSurfaceCreateInfoKHR info{};
        info.sType = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR;
        info.display = static_cast<wl_display*>(wayland->display);
        info.surface = static_cast<wl_surface*>(wayland->surface);
        return create(d->instance, &info, nullptr, out);
    }
    return VK_ERROR_EXTENSION_NOT_PRESENT;
#elif defined(__ANDROID__)
    (void)desc;
    if (surface->kind != PrSurfaceKind_AndroidWindow)
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    PFN_vkCreateAndroidSurfaceKHR create = reinterpret_cast<PFN_vkCreateAndroidSurfaceKHR>(
        d->vk.GetInstanceProcAddr(d->instance, "vkCreateAndroidSurfaceKHR"));
    if (create == nullptr)
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkAndroidSurfaceCreateInfoKHR info{};
    info.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR;
    info.window = static_cast<ANativeWindow*>(surface->handle);
    return create(d->instance, &info, nullptr, out);
#else
    (void)d;
    (void)surface;
    (void)desc;
    return VK_ERROR_EXTENSION_NOT_PRESENT;
#endif
}

VulkanExtensionFlags vulkanSharedMemoryExtensions(void) {
#if defined(_WIN32)
    return vulkanExtensionFlag(VulkanExtension_KHR_external_memory_win32);
#else
    return 0;
#endif
}

// The memory is the texture's alone, of a type that both the image and the handle allow.
VkResult vulkanSharedMemoryImport(VulkanDevice* d, void* handle, VkImage image, VkDeviceMemory PR_NULLABLE* PR_NONNULL out) {
    *out = VK_NULL_HANDLE;
#if defined(_WIN32)
    constexpr VkExternalMemoryHandleTypeFlagBits kind = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
    PFN_vkGetMemoryWin32HandlePropertiesKHR properties = reinterpret_cast<PFN_vkGetMemoryWin32HandlePropertiesKHR>(
        d->vk.GetDeviceProcAddr(d->device, "vkGetMemoryWin32HandlePropertiesKHR"));
    if (properties == nullptr)
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkMemoryWin32HandlePropertiesKHR handleProperties{.sType = VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
    VkResult result = properties(d->device, kind, handle, &handleProperties);
    if (result != VK_SUCCESS)
        return result;
    VkImageMemoryRequirementsInfo2 requirementsInfo{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2,
        .image = image,
    };
    VkMemoryRequirements2 requirements{.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2};
    d->vk.GetImageMemoryRequirements2(d->device, &requirementsInfo, &requirements);
    uint32_t types = requirements.memoryRequirements.memoryTypeBits & handleProperties.memoryTypeBits;
    if (types == 0)
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    VkMemoryDedicatedAllocateInfo dedicated{.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = image};
    VkImportMemoryWin32HandleInfoKHR import{
        .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR,
        .pNext = &dedicated,
        .handleType = kind,
        .handle = static_cast<HANDLE>(handle),
    };
    VkMemoryAllocateInfo info{
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .pNext = &import,
        .allocationSize = requirements.memoryRequirements.size,
    };
    while ((types & (1u << info.memoryTypeIndex)) == 0)
        ++info.memoryTypeIndex;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    result = d->vk.AllocateMemory(d->device, &info, nullptr, &memory);
    if (result != VK_SUCCESS)
        return result;
    result = d->vk.BindImageMemory(d->device, image, memory, 0);
    if (result != VK_SUCCESS) {
        d->vk.FreeMemory(d->device, memory, nullptr);
        return result;
    }
    *out = memory;
    return VK_SUCCESS;
#else
    (void)d;
    (void)handle;
    (void)image;
    return VK_ERROR_EXTENSION_NOT_PRESENT;
#endif
}

} // namespace pr_impl
