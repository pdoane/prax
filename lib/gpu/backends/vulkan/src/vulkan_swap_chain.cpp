// The Vulkan backend's swap chains.
//
// A swap chain presents in FIFO order. Its VkSwapchainKHR is made at the first acquire, at the extent that the acquire
// asks for, and made again whenever the extent changes or the surface reports it out of date. Each image is a texture
// of the device, with a slot, that the swap chain owns. Each frame in flight acquires with a semaphore of its own,
// which the submission that presents the frame waits for, and the submission signals a semaphore of the image's own
// that the present waits for.
//
// A surface is lost where the system takes its window's buffers away, as Android can. The next acquire opens another
// over the same window, and an acquire that cannot leaves it to the one after.

#include "gpu/backends/vulkan/src/vulkan_swap_chain.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/count_of.h"
#include "pr/mem.h"

#include "gpu/backends/vulkan/src/vulkan_platform.h"
#include "gpu/backends/vulkan/src/vulkan_resources.h"

namespace pr_impl {

namespace {

// The functions of the device's objects, which their creation installs.
extern const PrGpuSwapChain kSwapChainFunctions;

VulkanSwapChain* swapChainOf(PrGpuSwapChain* swapChain) {
    return static_cast<VulkanSwapChain*>(swapChain);
}

// Waits for every frame in flight to finish with the swap chain's images and semaphores. A present's wait on its
// semaphore has no fence, so only an idle queue says that the presentation engine is done with it.
void waitFrames(VulkanDevice* d, VulkanSwapChain* s) {
    PrGpuFence latest = 0;
    for (PrGpuFence fence : s->frameFences) {
        if (fence > latest)
            latest = fence;
    }
    if (latest != 0)
        d->waitFn(d, latest);
    if (!d->lost.load()) {
        prMutexLock(&d->mutex);
        vulkanCheck(d, d->vk.QueueWaitIdle(d->queue));
        prMutexUnlock(&d->mutex);
    }
}

// Frees the textures of the swap chain's images, whose work is done, with their views, and destroys their semaphores.
// Called after waitFrames.
void releaseImages(VulkanDevice* d, VulkanSwapChain* s) {
    prMutexLock(&d->mutex);
    for (uint32_t i = 0; i < s->images.count; ++i) {
        if (s->images.data[i].slot != 0)
            vulkanSlotFree(d, s->images.data[i].slot);
        d->vk.DestroySemaphore(d->device, s->images.data[i].rendered, nullptr);
    }
    prMutexUnlock(&d->mutex);
    s->images.count = 0;
}

// Notes what a failure of Vulkan's says of the surface, and returns the status that it gives the frame: Lost if the
// device is lost, and InvalidState otherwise.
PrStatus failed(VulkanDevice* d, VulkanSwapChain* s, VkResult result) {
    if (result == VK_ERROR_SURFACE_LOST_KHR)
        s->surfaceLost = true;
    vulkanCheck(d, result);
    return d->lost.load() ? PrStatus_Lost : PrStatus_InvalidState;
}

// Makes the swap chain's VkSwapchainKHR at `extent`, in place of the one that it had. Returns InvalidState if the
// surface cannot take images now, as while its window is minimized or once it is lost.
PrStatus rebuild(VulkanDevice* d, VulkanSwapChain* s, VkExtent2D requested) {
    waitFrames(d, s);
    VkExtent2D extent = requested;
    VkSurfaceCapabilitiesKHR capabilities;
    VkResult known = d->vk.GetPhysicalDeviceSurfaceCapabilitiesKHR(d->physical, s->nativeSurface, &capabilities);
    if (known != VK_SUCCESS)
        return failed(d, s, known);
    if (capabilities.maxImageExtent.width == 0 || capabilities.maxImageExtent.height == 0)
        return PrStatus_InvalidState;
    if (extent.width < capabilities.minImageExtent.width)
        extent.width = capabilities.minImageExtent.width;
    if (extent.height < capabilities.minImageExtent.height)
        extent.height = capabilities.minImageExtent.height;
    if (extent.width > capabilities.maxImageExtent.width)
        extent.width = capabilities.maxImageExtent.width;
    if (extent.height > capabilities.maxImageExtent.height)
        extent.height = capabilities.maxImageExtent.height;
    uint32_t images = kSwapChainFrames + 1;
    if (images < capabilities.minImageCount)
        images = capabilities.minImageCount;
    if (capabilities.maxImageCount != 0 && images > capabilities.maxImageCount)
        images = capabilities.maxImageCount;

    VkSwapchainCreateInfoKHR info{};
    info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    info.surface = s->nativeSurface;
    info.minImageCount = images;
    info.imageFormat = s->format;
    info.imageColorSpace = s->space;
    info.imageExtent = extent;
    info.imageArrayLayers = 1;
    info.imageUsage = s->usage;
    info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    // The frames are upright, so where a display is turned, as a phone's is, the compositor turns them.
    info.preTransform = capabilities.currentTransform;
    if ((capabilities.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) != 0)
        info.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    info.compositeAlpha = s->compositeAlpha;
    info.presentMode = s->presentMode;
    info.clipped = VK_TRUE;
    info.oldSwapchain = s->swapChain;
    VkSwapchainKHR created = VK_NULL_HANDLE;
    VkResult result = d->vk.CreateSwapchainKHR(d->device, &info, nullptr, &created);
    releaseImages(d, s);
    if (s->swapChain != VK_NULL_HANDLE)
        d->vk.DestroySwapchainKHR(d->device, s->swapChain, nullptr);
    s->swapChain = VK_NULL_HANDLE;
    if (result != VK_SUCCESS)
        return failed(d, s, result);
    s->swapChain = created;
    s->extent = requested;

    uint32_t count = 0;
    d->vk.GetSwapchainImagesKHR(d->device, created, &count, nullptr);
    RawArray<VkImage> handles;
    handles.resize(count);
    d->vk.GetSwapchainImagesKHR(d->device, created, &count, handles.data);
    PrGpuTextureUsageFlags usage = PrGpuTextureUsageFlag_RenderTarget;
    if ((s->usage & VK_IMAGE_USAGE_SAMPLED_BIT) != 0)
        usage |= PrGpuTextureUsageFlag_Sampled;
    PrGpuTextureDesc desc = prGpuTextureDesc2d(s->info.format, PrUVec2{extent.width, extent.height}, usage);
    PrStatus status = PrStatus_Ok;
    prMutexLock(&d->mutex);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t slot = vulkanTextureAdd(d, VulkanImage{.image = handles.data[i]}, &desc);
        if (slot != 0)
            vulkanResourceAt(d, slot).presentable = true;
        VkSemaphoreCreateInfo semaphoreInfo{};
        semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        VkSemaphore rendered = VK_NULL_HANDLE;
        if (slot == 0 || !vulkanCheck(d, d->vk.CreateSemaphore(d->device, &semaphoreInfo, nullptr, &rendered))) {
            s->images.push(VulkanSwapImage{handles.data[i], slot, rendered});
            status = PrStatus_Limit;
            break;
        }
        s->images.push(VulkanSwapImage{handles.data[i], slot, rendered});
    }
    prMutexUnlock(&d->mutex);
    handles.reset();
    return status;
}

// Chooses the surface format for the intent, and the format and color space that the swap chain reports.
void chooseFormat(VulkanDevice* d, VulkanSwapChain* s, PrGpuSwapChainIntent intent) {
    uint32_t count = 0;
    d->vk.GetPhysicalDeviceSurfaceFormatsKHR(d->physical, s->nativeSurface, &count, nullptr);
    RawArray<VkSurfaceFormatKHR> formats;
    formats.resize(count);
    d->vk.GetPhysicalDeviceSurfaceFormatsKHR(d->physical, s->nativeSurface, &count, formats.data);
    struct Choice {
        VkFormat format;
        VkColorSpaceKHR space;
        PrColorSpace reported;
    };
    // HDR and wide gamut present HDR10, which a display in HDR mode shows without conversion, or linear scRGB where the
    // surface takes no HDR10, as the Direct3D 12 backend chooses, so that the two show a frame alike. Android presents
    // linear scRGB alone, whose colors are relative to SDR white as its display's headroom is.
    const Choice hdr[] = {
#if !defined(__ANDROID__)
        {VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT, PrColorSpace_Rec2100Pq},
#endif
        {VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT, PrColorSpace_SrgbLinear},
    };
    const Choice sdr[] = {
        {VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, PrColorSpace_Srgb},
        {VK_FORMAT_R8G8B8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, PrColorSpace_Srgb},
    };
    Choice chosen = {
        formats.count != 0 ? formats.data[0].format : VK_FORMAT_B8G8R8A8_UNORM,
        formats.count != 0 ? formats.data[0].colorSpace : VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
        PrColorSpace_Srgb,
    };
    bool found = false;
    if (intent != PrGpuSwapChainIntent_Sdr) {
        for (const Choice& choice : hdr) {
            for (uint32_t i = 0; i < formats.count && !found; ++i) {
                if (formats.data[i].format == choice.format && formats.data[i].colorSpace == choice.space) {
                    chosen = choice;
                    found = true;
                }
            }
        }
    }
    for (const Choice& choice : sdr) {
        for (uint32_t i = 0; i < formats.count && !found; ++i) {
            if (formats.data[i].format == choice.format && formats.data[i].colorSpace == choice.space) {
                chosen = choice;
                found = true;
            }
        }
    }
    formats.reset();
    s->format = chosen.format;
    s->space = chosen.space;
    s->info.format = vulkanGpuFormat(chosen.format);
    s->info.space = chosen.reported;
}

// Returns the present mode that gives `sync` where `surface` has it, or FIFO, which every surface has, and writes the
// sync that the mode gives to `given`.
//
// Vsync is the newest frame (Latest) over a Wayland surface. A FIFO present waits, without a limit, for the
// compositor's frame callbacks, which it sends none of for a surface that it does not show, so a present to a hidden
// window would block its thread for good. Presenting the newest frame never waits, and what draws the window paces it
// by the same callbacks.
VkPresentModeKHR presentModeOf(VulkanDevice* d, VkSurfaceKHR surface, PrSurfaceKind kind, PrGpuSwapChainSync sync,
        PrGpuSwapChainSync* given) {
    if (kind == PrSurfaceKind_Wayland && sync == PrGpuSwapChainSync_Vsync)
        sync = PrGpuSwapChainSync_Latest;
    *given = PrGpuSwapChainSync_Vsync;
    VkPresentModeKHR wanted = VK_PRESENT_MODE_FIFO_KHR;
    switch (sync) {
        case PrGpuSwapChainSync_Vsync:
            return VK_PRESENT_MODE_FIFO_KHR;
        case PrGpuSwapChainSync_Latest:
            wanted = VK_PRESENT_MODE_MAILBOX_KHR;
            break;
        case PrGpuSwapChainSync_Immediate:
            wanted = VK_PRESENT_MODE_IMMEDIATE_KHR;
            break;
    }
    if (d->vk.GetPhysicalDeviceSurfacePresentModesKHR == nullptr)
        return VK_PRESENT_MODE_FIFO_KHR;
    VkPresentModeKHR modes[8] = {};
    uint32_t count = countOf(modes);
    VkResult result = d->vk.GetPhysicalDeviceSurfacePresentModesKHR(d->physical, surface, &count, modes);
    if (result != VK_SUCCESS && result != VK_INCOMPLETE)
        return VK_PRESENT_MODE_FIFO_KHR;
    for (uint32_t i = 0; i < count; ++i) {
        if (modes[i] == wanted) {
            *given = sync;
            return wanted;
        }
    }
    return VK_PRESENT_MODE_FIFO_KHR;
}

// Opens a VkSurfaceKHR over the swap chain's surface, and chooses from what it allows how the swap chain presents.
// Returns false if the surface opens none that the device's queue presents to.
bool openSurface(VulkanDevice* d, VulkanSwapChain* s) {
    VkSurfaceKHR native = VK_NULL_HANDLE;
    if (vulkanSurfaceCreate(d, &s->surface, &s->desc, &native) != VK_SUCCESS)
        return false;
    VkBool32 supported = VK_FALSE;
    d->vk.GetPhysicalDeviceSurfaceSupportKHR(d->physical, d->queueFamily, native, &supported);
    if (!supported) {
        d->vk.DestroySurfaceKHR(d->instance, native, nullptr);
        return false;
    }
    VkSurfaceCapabilitiesKHR capabilities{};
    d->vk.GetPhysicalDeviceSurfaceCapabilitiesKHR(d->physical, native, &capabilities);
    s->nativeSurface = native;
    s->presentMode = presentModeOf(d, native, s->surface.kind, s->desc.sync, &s->sync);
    // A transparent swap chain presents premultiplied alpha where the surface composes it, and opaque elsewhere.
    s->compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if ((s->desc.flags & PrGpuSwapChainFlag_Transparent) != 0 &&
            (capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR) != 0)
        s->compositeAlpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
    // The images may be copied from and into, because a draw that reads its target may copy it. They are also sampled
    // and read as input attachments if the surface allows it.
    constexpr VkImageUsageFlags kOptional = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
    s->usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
        (capabilities.supportedUsageFlags & kOptional);
    bool android = s->surface.kind == PrSurfaceKind_AndroidWindow;
    chooseFormat(d, s, android && !s->surface.extendedRange ? PrGpuSwapChainIntent_Sdr : s->desc.intent);
    return true;
}

// Destroys the VkSurfaceKHR, if one is open, and the swap chain over it, once the frames in flight are done.
void closeSurface(VulkanDevice* d, VulkanSwapChain* s) {
    waitFrames(d, s);
    releaseImages(d, s);
    if (s->swapChain != VK_NULL_HANDLE)
        d->vk.DestroySwapchainKHR(d->device, s->swapChain, nullptr);
    if (s->nativeSurface != VK_NULL_HANDLE)
        d->vk.DestroySurfaceKHR(d->instance, s->nativeSurface, nullptr);
    s->swapChain = VK_NULL_HANDLE;
    s->nativeSurface = VK_NULL_HANDLE;
    s->surfaceLost = false;
}

PrStatus swapChainCreate(PrGpuDevice* device, const PrSurface* surface, const PrGpuSwapChainDesc* desc,
        PrGpuSwapChain* PR_NULLABLE* PR_NONNULL out) {
    VulkanDevice* d = vulkanDevice(device);
    if (d->vk.CreateSwapchainKHR == nullptr || d->vk.GetPhysicalDeviceSurfaceSupportKHR == nullptr)
        return PrStatus_NotSupported;
    VulkanSwapChain* s = allocZeroed<VulkanSwapChain>();
    static_cast<PrGpuSwapChain&>(*s) = kSwapChainFunctions;
    gpuSharedSwapChainInit(s, device, surface, desc);
    if (!openSurface(d, s)) {
        prMemoryFree(s);
        return PrStatus_NotSupported;
    }
    s->current = UINT32_MAX;
    for (VkSemaphore& acquired : s->acquired) {
        VkSemaphoreCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        vulkanCheck(d, d->vk.CreateSemaphore(d->device, &info, nullptr, &acquired));
    }
    *out = s;
    return PrStatus_Ok;
}

void swapChainDestroy(PrGpuSwapChain* swapChain) {
    PrGpuDevice* device = static_cast<GpuSharedSwapChain*>(swapChain)->device;
    VulkanDevice* d = vulkanDevice(device);
    VulkanSwapChain* s = swapChainOf(swapChain);
    closeSurface(d, s);
    for (VkSemaphore acquired : s->acquired)
        d->vk.DestroySemaphore(d->device, acquired, nullptr);
    s->images.reset();
    prMemoryFree(s);
}

void swapChainWait(PrGpuSwapChain* swapChain) {
    PrGpuDevice* device = static_cast<GpuSharedSwapChain*>(swapChain)->device;
    VulkanSwapChain* s = swapChainOf(swapChain);
    PrGpuFence fence = s->frameFences[s->frame];
    if (fence != 0)
        device->waitFn(device, fence);
    s->waited = true;
}

PrStatus swapChainAcquire(PrGpuSwapChain* swapChain, PrUVec2 extent, PrGpuSwapChainFrame* out) {
    if (gpuSharedSwapChainAcquireCapture(static_cast<GpuSharedSwapChain*>(swapChain), extent, &out->color))
        return PrStatus_Ok;
    PrGpuDevice* device = static_cast<GpuSharedSwapChain*>(swapChain)->device;
    VulkanDevice* d = vulkanDevice(device);
    VulkanSwapChain* s = swapChainOf(swapChain);
    PR_ASSERT(s->current == UINT32_MAX);
    if (!s->waited)
        swapChainWait(swapChain);
    s->waited = false;
    for (uint32_t attempt = 0; attempt < 2; ++attempt) {
        if (s->surfaceLost)
            closeSurface(d, s);
        if (s->nativeSurface == VK_NULL_HANDLE && !openSurface(d, s))
            return PrStatus_InvalidState;
        if (s->swapChain == VK_NULL_HANDLE || s->extent.width != extent.x || s->extent.height != extent.y) {
            PrStatus status = rebuild(d, s, VkExtent2D{extent.x, extent.y});
            if (s->surfaceLost)
                continue;
            if (status != PrStatus_Ok)
                return status;
        }
        uint32_t image = 0;
        VkResult result = d->vk.AcquireNextImageKHR(d->device, s->swapChain, UINT64_MAX, s->acquired[s->frame],
            VK_NULL_HANDLE, &image);
        if (result == VK_ERROR_OUT_OF_DATE_KHR) {
            s->extent = VkExtent2D{0, 0};
            continue;
        }
        if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
            PrStatus status = failed(d, s, result);
            if (s->surfaceLost)
                continue;
            return status;
        }
        s->current = image;
        out->color = PrGpuTexture{s->images.data[image].slot};
        return PrStatus_Ok;
    }
    return PrStatus_InvalidState;
}

void swapChainPresent(PrGpuSwapChain* swapChain, PrGpuCommands* commands) {
    if (gpuSharedSwapChainPresentCapture(static_cast<GpuSharedSwapChain*>(swapChain), commands))
        return;
    VulkanSwapChain* s = swapChainOf(swapChain);
    if (s->current == UINT32_MAX)
        return;
    vulkanCommands(commands)->presents.push(VulkanPresent{s, s->current, s->acquired[s->frame]});
}

// The functions of the device's objects.
constexpr PrGpuSwapChain kSwapChainFunctions = {
    .deviceFn = gpuSharedSwapChainDevice,
    .infoFn = gpuSharedSwapChainInfo,
    .destroyFn = swapChainDestroy,
    .waitFn = swapChainWait,
    .acquireFn = swapChainAcquire,
    .presentFn = swapChainPresent,
    .requestCaptureFn = gpuSharedSwapChainRequestCapture,
    .cancelCaptureFn = gpuSharedSwapChainCancelCapture,
};

} // namespace

void vulkanSwapChainPresentAll(VulkanDevice* d, VulkanCommands* c) {
    for (uint32_t i = 0; i < c->presents.count; ++i) {
        const VulkanPresent& present = c->presents.data[i];
        VulkanSwapChain* s = present.swapChain;
        VkPresentInfoKHR info{};
        info.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        info.waitSemaphoreCount = 1;
        info.pWaitSemaphores = &s->images.data[present.image].rendered;
        info.swapchainCount = 1;
        info.pSwapchains = &s->swapChain;
        info.pImageIndices = &present.image;
        VkResult result = d->lost.load() ? VK_ERROR_DEVICE_LOST : d->vk.QueuePresentKHR(d->queue, &info);
        // An out-of-date swap chain is made again at the next acquire, and so is a lost surface.
        if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR)
            s->extent = VkExtent2D{0, 0};
        else if (result != VK_SUCCESS)
            failed(d, s, result);
        s->frameFences[s->frame] = c->fence;
        s->frame = (s->frame + 1) % kSwapChainFrames;
        s->current = UINT32_MAX;
    }
}

void vulkanSwapChainFunctions(VulkanDevice* d) {
    d->swapChainCreateFn = swapChainCreate;
}

} // namespace pr_impl
