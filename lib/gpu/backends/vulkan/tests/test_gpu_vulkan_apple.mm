// The tests of the Vulkan backend that present to a view of AppKit, through MoltenVK, under the validation layer. They
// lose the view's surface through the backend's own table of Vulkan's functions, since no system loses one on request.

#include "pr/gpu_vulkan.h"
#include "pr/mem.h"
#include "pr/surface.h"

#include "gpu/backends/vulkan/src/vulkan_internal.h"

#include "tools/harness/test.h"

#import <AppKit/AppKit.h>

namespace pr_impl {

namespace {

// Vulkan's functions, each of which says that the surface is lost while its count lasts.
struct LostSurface {
    PFN_vkAcquireNextImageKHR acquire;
    PFN_vkQueuePresentKHR present;
    PFN_vkCreateSwapchainKHR create;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR capabilities;
    PFN_vkDestroySurfaceKHR destroy;
    uint32_t acquires;
    uint32_t presents;
    uint32_t creates;
    uint32_t queries;
    uint32_t closed;        // the surfaces destroyed
};

LostSurface lost;

bool loses(uint32_t& count) {
    if (count == 0)
        return false;
    --count;
    return true;
}

// Puts the functions that lose the surface into the device's table.
void loseSurfaces(PrGpuDevice* device) {
    VulkanFunctions& vk = vulkanDevice(device)->vk;
    lost = LostSurface{
        .acquire = vk.AcquireNextImageKHR,
        .present = vk.QueuePresentKHR,
        .create = vk.CreateSwapchainKHR,
        .capabilities = vk.GetPhysicalDeviceSurfaceCapabilitiesKHR,
        .destroy = vk.DestroySurfaceKHR,
    };
    vk.AcquireNextImageKHR = [](VkDevice d, VkSwapchainKHR swapChain, uint64_t timeout, VkSemaphore semaphore,
            VkFence fence, uint32_t* image) {
        return loses(lost.acquires) ? VK_ERROR_SURFACE_LOST_KHR : lost.acquire(d, swapChain, timeout, semaphore, fence, image);
    };
    // The present runs, so that its semaphore is waited for, as it is where a present reports the loss.
    vk.QueuePresentKHR = [](VkQueue queue, const VkPresentInfoKHR* info) {
        VkResult result = lost.present(queue, info);
        return loses(lost.presents) ? VK_ERROR_SURFACE_LOST_KHR : result;
    };
    vk.CreateSwapchainKHR = [](VkDevice d, const VkSwapchainCreateInfoKHR* info, const VkAllocationCallbacks* allocator,
            VkSwapchainKHR* out) {
        return loses(lost.creates) ? VK_ERROR_SURFACE_LOST_KHR : lost.create(d, info, allocator, out);
    };
    vk.GetPhysicalDeviceSurfaceCapabilitiesKHR = [](VkPhysicalDevice physical, VkSurfaceKHR surface,
            VkSurfaceCapabilitiesKHR* out) {
        return loses(lost.queries) ? VK_ERROR_SURFACE_LOST_KHR : lost.capabilities(physical, surface, out);
    };
    vk.DestroySurfaceKHR = [](VkInstance instance, VkSurfaceKHR surface, const VkAllocationCallbacks* allocator) {
        ++lost.closed;
        lost.destroy(instance, surface, allocator);
    };
}

// Acquires a frame at `extent`, and clears and presents it if there is one. Returns the acquire's status.
PrStatus showFrame(PrGpuDevice* device, PrGpuSwapChain* swapChain, PrUVec2 extent) {
    PrGpuSwapChainFrame frame{};
    PrStatus status = prGpuSwapChainAcquire(swapChain, extent, &frame);
    if (status != PrStatus_Ok)
        return status;
    PrGpuCommands* commands = nullptr;
    REQUIRE(prGpuCommandsBegin(device, nullptr, &commands));
    prGpuCommandsTextureBarrier(commands, frame.color, PrGpuSubresources{}, PrGpuAccessFlag_Discard,
        PrGpuAccessFlag_ColorAttachment);
    PrGpuPassDesc pass = prGpuPassDescColor(frame.color, PrGpuLoad_Clear, PrColor{0, 1, 0, 1});
    prGpuPassEnd(prGpuPassBegin(commands, &pass));
    prGpuCommandsTextureBarrier(commands, frame.color, PrGpuSubresources{}, PrGpuAccessFlag_ColorAttachment,
        PrGpuAccessFlag_Present);
    prGpuSwapChainPresent(swapChain, commands);
    prGpuCommandsSubmit(commands);
    return status;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("vulkan captures a frame into the swap chain's own texture, which never takes a present's layout") {
    PrGpuVulkanOptions options = prGpuVulkanOptionsDefault();
    options.validation = true;
    PrGpuDevice* device = prGpuVulkanCreate(&options);
    if (prGpuDeviceLostStatus(device) == PrStatus_NotSupported) {
        MESSAGE("no Vulkan device with the features that the backend needs");
        prGpuDeviceDestroy(device);
        return;
    }
    @autoreleasepool {
        // The view is in no window, so its layer shows nothing.
        NSView* view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 32, 32)];
        PrSurface surface{PrSurfaceKind_NsView, (__bridge void*)view};
        PrGpuSwapChainDesc desc{.intent = PrGpuSwapChainIntent_Sdr};
        PrGpuSwapChain* swapChain = nullptr;
        REQUIRE(prGpuSwapChainCreate(device, surface, &desc, &swapChain) == PrStatus_Ok);
        struct Captured {
            uint32_t calls = 0;
            PrGpuFormat format = PrGpuFormat_None;
            PrUVec2 extent{};
            uint8_t first[4] = {};
        } captured;
        PrGpuCaptureFn capture = [](void* PR_NULLABLE context, PrPixelView texels, PrGpuSwapChainInfo info) {
            Captured& c = *static_cast<Captured*>(context);
            ++c.calls;
            c.format = info.format;
            c.extent = texels.extent;
            if (texels.data != nullptr)
                prMemCopy(c.first, texels.data, 4);
        };
        prGpuSwapChainRequestCapture(swapChain, capture, &captured);
        prGpuSwapChainWait(swapChain);
        PrGpuSwapChainFrame frame{};
        REQUIRE(prGpuSwapChainAcquire(swapChain, PrUVec2{24, 16}, &frame) == PrStatus_Ok);
        PrGpuTexture texture = frame.color;
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(device, nullptr, &commands));
        prGpuCommandsTextureBarrier(commands, texture, PrGpuSubresources{}, PrGpuAccessFlag_Discard,
            PrGpuAccessFlag_ColorAttachment);
        PrGpuPassDesc pass = prGpuPassDescColor(texture, PrGpuLoad_Clear, PrColor{0, 1, 0, 1});
        prGpuPassEnd(prGpuPassBegin(commands, &pass));
        prGpuCommandsTextureBarrier(commands, texture, PrGpuSubresources{}, PrGpuAccessFlag_ColorAttachment,
            PrGpuAccessFlag_Present);
        prGpuSwapChainPresent(swapChain, commands);
        prGpuDeviceWait(device, prGpuCommandsSubmit(commands));
        prGpuDeviceWaitIdle(device);
        CHECK(captured.calls == 1);
        CHECK(captured.extent.x == 24);
        CHECK(captured.extent.y == 16);
        // Green, in the swap chain's format, whose blue and red channels are where its format places them.
        CHECK(captured.first[1] == 255);
        CHECK(captured.first[3] == 255);
        CHECK(captured.first[0] + captured.first[2] == 0);
        prGpuSwapChainDestroy(swapChain);
    }
    CHECK(prGpuDeviceValidationErrors(device) == 0);
    prGpuDeviceDestroy(device);
}

TEST_CASE("vulkan opens a lost surface again, whichever call loses it, and keeps trying while it stays lost") {
    PrGpuVulkanOptions options = prGpuVulkanOptionsDefault();
    options.validation = true;
    PrGpuDevice* device = prGpuVulkanCreate(&options);
    if (prGpuDeviceLostStatus(device) == PrStatus_NotSupported) {
        MESSAGE("no Vulkan device with the features that the backend needs");
        prGpuDeviceDestroy(device);
        return;
    }
    @autoreleasepool {
        NSView* view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 32, 32)];
        PrSurface surface{PrSurfaceKind_NsView, (__bridge void*)view};
        PrGpuSwapChainDesc desc{.intent = PrGpuSwapChainIntent_Sdr};
        loseSurfaces(device);
        PrGpuSwapChain* swapChain = nullptr;
        REQUIRE(prGpuSwapChainCreate(device, surface, &desc, &swapChain) == PrStatus_Ok);
        const PrUVec2 extent{32, 32};
        CHECK(showFrame(device, swapChain, extent) == PrStatus_Ok);
        CHECK(lost.closed == 0);

        // The acquire that finds the surface lost opens another and has its frame.
        lost.acquires = 1;
        CHECK(showFrame(device, swapChain, extent) == PrStatus_Ok);
        CHECK(lost.closed == 1);

        // A resize finds it lost, as it asks for the surface's extents or makes the swap chain.
        lost.queries = 1;
        CHECK(showFrame(device, swapChain, PrUVec2{24, 32}) == PrStatus_Ok);
        CHECK(lost.closed == 2);
        lost.creates = 1;
        CHECK(showFrame(device, swapChain, extent) == PrStatus_Ok);
        CHECK(lost.closed == 3);

        // The present that finds it lost leaves it to the next acquire.
        lost.presents = 1;
        CHECK(showFrame(device, swapChain, extent) == PrStatus_Ok);
        CHECK(lost.closed == 3);
        CHECK(showFrame(device, swapChain, extent) == PrStatus_Ok);
        CHECK(lost.closed == 4);

        // While it stays lost there is no frame, but the device is not lost, and the surface comes back.
        lost.acquires = 4;
        CHECK(showFrame(device, swapChain, extent) == PrStatus_InvalidState);
        CHECK(showFrame(device, swapChain, extent) == PrStatus_InvalidState);
        CHECK(!prGpuDeviceIsLost(device));
        CHECK(showFrame(device, swapChain, extent) == PrStatus_Ok);
        prGpuDeviceWaitIdle(device);
        prGpuSwapChainDestroy(swapChain);
    }
    CHECK(prGpuDeviceValidationErrors(device) == 0);
    prGpuDeviceDestroy(device);
}
