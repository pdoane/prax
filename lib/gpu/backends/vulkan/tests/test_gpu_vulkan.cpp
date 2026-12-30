// The tests of what only the Vulkan backend has: recording into the application's command buffers and passes,
// presenting to a window's swap chain, and a clean run under the validation layer. The interface's own tests run on
// Vulkan as well.

#include "pr/array.h"
#include "pr/gpu_vulkan.h"
#include "pr/mem.h"

#include "gpu/tests/kTestGpuNativeShaders.h"
#include "gpu/tests/kTestGpuShaders.h"
#include "tools/harness/harness_gpu.h"

#include "tools/harness/test.h"

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

#if defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

using namespace harness;
using namespace pr;

namespace pr_impl {

namespace {

// The root data of the test shaders, as test_gpu_native.slang declares it.
struct Push {
    uint32_t output;
    uint32_t count;
    uint32_t scale;
};

struct Uniforms {
    float color[4];
};

// A device on the default adapter, with validation, and the test shaders. A test that finds no Vulkan device skips. The
// device's validation layer reports no error by the end of a test.
struct Fixture {
    PrGpuDevice* device = nullptr;
    PrGpuShaderLibrary* library = nullptr;

    explicit Fixture(bool withoutBindless = false) {
        PrGpuVulkanOptions options = prGpuVulkanOptionsDefault();
        options.validation = true;
        options.withheldFeatures = withoutBindless ? PrGpuFeatureFlag_Bindless : 0u;
        // Without a pool, the device's creation is done when the constructor returns.
        device = prGpuVulkanCreate(&options);
        PrStatus status = prGpuDeviceLostStatus(device);
        if (status == PrStatus_NotSupported) {
            MESSAGE("no Vulkan device with the features that the backend needs");
            prGpuDeviceDestroy(device);
            device = nullptr;
            return;
        }
        REQUIRE(status == PrStatus_Ok);
        REQUIRE(prGpuShaderLibraryCreate(device, kTestGpuNativeShaders, sizeof(kTestGpuNativeShaders), &library) ==
            PrStatus_Ok);
    }

    ~Fixture() {
        if (device == nullptr)
            return;
        prGpuShaderLibraryDestroy(library);
        uint32_t errors = prGpuDeviceValidationErrors(device);
        prGpuDeviceDestroy(device);
        CHECK(errors == 0);
    }

    // Returns true if shaders reach resources by handle, as some of the test shaders do.
    bool bindless() const {
        return (prGpuDeviceInfo(device).features & PrGpuFeatureFlag_Bindless) != 0;
    }

    PrGpuBuffer buffer(uint64_t size, PrGpuBufferUsageFlags usage, PrGpuMemory memory = PrGpuMemory_Device) {
        PrGpuBufferDesc desc{.size = size, .usage = usage, .memory = memory};
        PrGpuBuffer made{};
        REQUIRE(prGpuBufferCreate(device, &desc, &made) == PrStatus_Ok);
        return made;
    }

    PrGpuTexture target() {
        PrGpuTextureUsageFlags usage = PrGpuTextureUsageFlag_RenderTarget;
        PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{8, 8}, usage);
        PrGpuTexture texture{};
        REQUIRE(prGpuTextureCreate(device, &desc, &texture) == PrStatus_Ok);
        return texture;
    }

    PrGpuPipeline upperHalf() {
        PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(library);
        desc.vertex = "upperHalf";
        desc.fragment = "solid";
        desc.topology = PrGpuTopology_TriangleStrip;
        desc.formats.colorCount = 1;
        desc.formats.color[0] = PrGpuFormat_Rgba8;
        PrGpuPipeline pipeline{};
        REQUIRE(prGpuPipelineCreateGraphics(device, &desc, &pipeline) == PrStatus_Ok);
        return pipeline;
    }

    // Copies the words of `buffer` into readback memory, waits for them, and returns them.
    Array<uint32_t> words(PrGpuBuffer buffer, uint32_t count) {
        PrGpuBuffer readback = this->buffer(uint64_t(count) * 4, 0, PrGpuMemory_Readback);
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(device, nullptr, &commands));
        prGpuCommandsBufferBarrier(commands, buffer, PrGpuAccessFlag_ShaderWrite | PrGpuAccessFlag_CopyWrite,
            PrGpuAccessFlag_CopyRead);
        prGpuCommandsCopyBuffer(commands, buffer, 0, readback, 0, uint64_t(count) * 4);
        prGpuDeviceWait(device, prGpuCommandsSubmit(commands));
        Array<uint32_t> out(count);
        prMemCopy(out.data(), prGpuBufferMap(device, readback), size_t(count) * 4);
        prGpuBufferRelease(device, readback);
        return out;
    }
};

// An application's own use of Vulkan on the device's VkDevice: a command pool whose command buffers it records, and
// views of the images that it renders into.
struct AppVulkan {
    VkDevice device = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    PFN_vkDestroyCommandPool destroyPool = nullptr;
    PFN_vkAllocateCommandBuffers allocate = nullptr;
    PFN_vkBeginCommandBuffer beginBuffer = nullptr;
    PFN_vkEndCommandBuffer endBuffer = nullptr;
    PFN_vkCreateImageView createView = nullptr;
    PFN_vkDestroyImageView destroyImageView = nullptr;
    PFN_vkCmdBeginRendering cmdBeginRendering = nullptr;
    PFN_vkCmdEndRendering cmdEndRendering = nullptr;
    PFN_vkCmdSetScissor cmdSetScissor = nullptr;

    explicit AppVulkan(PrGpuDevice* gpu) {
        PFN_vkGetInstanceProcAddr getInstanceProcAddr =
            reinterpret_cast<PFN_vkGetInstanceProcAddr>(prGpuDeviceNative(gpu).vulkan.getInstanceProcAddr);
        VkInstance instance = static_cast<VkInstance>(prGpuDeviceNative(gpu).vulkan.instance);
        device = static_cast<VkDevice>(prGpuDeviceNative(gpu).vulkan.device);
        PFN_vkGetDeviceProcAddr get =
            reinterpret_cast<PFN_vkGetDeviceProcAddr>(getInstanceProcAddr(instance, "vkGetDeviceProcAddr"));
        PFN_vkCreateCommandPool createPool =
            reinterpret_cast<PFN_vkCreateCommandPool>(get(device, "vkCreateCommandPool"));
        destroyPool = reinterpret_cast<PFN_vkDestroyCommandPool>(get(device, "vkDestroyCommandPool"));
        allocate = reinterpret_cast<PFN_vkAllocateCommandBuffers>(get(device, "vkAllocateCommandBuffers"));
        beginBuffer = reinterpret_cast<PFN_vkBeginCommandBuffer>(get(device, "vkBeginCommandBuffer"));
        endBuffer = reinterpret_cast<PFN_vkEndCommandBuffer>(get(device, "vkEndCommandBuffer"));
        createView = reinterpret_cast<PFN_vkCreateImageView>(get(device, "vkCreateImageView"));
        destroyImageView = reinterpret_cast<PFN_vkDestroyImageView>(get(device, "vkDestroyImageView"));
        cmdBeginRendering = reinterpret_cast<PFN_vkCmdBeginRendering>(get(device, "vkCmdBeginRendering"));
        cmdEndRendering = reinterpret_cast<PFN_vkCmdEndRendering>(get(device, "vkCmdEndRendering"));
        cmdSetScissor = reinterpret_cast<PFN_vkCmdSetScissor>(get(device, "vkCmdSetScissor"));
        VkCommandPoolCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        REQUIRE(createPool(device, &info, nullptr, &pool) == VK_SUCCESS);
    }

    ~AppVulkan() {
        destroyPool(device, pool, nullptr);
    }

    // Returns a command buffer of the pool, recording.
    VkCommandBuffer begin() {
        VkCommandBufferAllocateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        info.commandPool = pool;
        info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        info.commandBufferCount = 1;
        VkCommandBuffer buffer = VK_NULL_HANDLE;
        REQUIRE(allocate(device, &info, &buffer) == VK_SUCCESS);
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        beginBuffer(buffer, &begin);
        return buffer;
    }

    // Returns a view of an 8-bit RGBA image's first level and layer.
    VkImageView view(VkImage image) {
        VkImageViewCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        info.image = image;
        info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        info.format = VK_FORMAT_R8G8B8A8_UNORM;
        info.subresourceRange = VkImageSubresourceRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageView made = VK_NULL_HANDLE;
        REQUIRE(createView(device, &info, nullptr, &made) == VK_SUCCESS);
        return made;
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("vulkan records into the application's command buffer, around the application's own work, and submits it") {
    Fixture f;
    if (f.device == nullptr || !f.bindless())
        return;
    AppVulkan app(f.device);
    VkCommandBuffer native = app.begin();

    // An upload made before the submission is visible to all of the submission's work, including the work in the
    // application's native command buffer.
    PrGpuBuffer output = f.buffer(16, PrGpuBufferUsageFlag_Storage);
    PrGpuPipeline pipeline{};
    REQUIRE(prGpuPipelineCreateCompute(f.device, f.library, "fill", "fill", &pipeline) == PrStatus_Ok);
    PrGpuCommandsOptions options = prGpuCommandsOptionsDefault();
    PrGpuNativeCommands appCommands{.kind = PrGpuNativeCommandsKind_Vulkan, .vulkan = native};
    options.native = &appCommands;
    PrGpuCommands* commands = nullptr;
    REQUIRE(prGpuCommandsBegin(f.device, &options, &commands));
    uint32_t seed[4] = {9, 9, 9, 9};
    prGpuBufferUpload(f.device, output, 0, seed, sizeof(seed));
    Push push{.output = prGpuBufferStorageHandle(f.device, output), .count = 2, .scale = 11};
    prGpuCommandsSetPipeline(commands, pipeline);
    prGpuCommandsSetPush(commands, &push, sizeof(push));
    prGpuCommandsDispatch(commands, PrGpuExtent{1, 1, 1});
    PrGpuNativeStateFlags changed = prGpuNativeStateSync(commands);
    CHECK((changed & PrGpuNativeStateFlag_Pipeline) != 0);
    CHECK((changed & PrGpuNativeStateFlag_Push) != 0);
    app.endBuffer(native);
    PrGpuFence fence = prGpuCommandsSubmit(commands);
    prGpuDeviceWait(f.device, fence);
    CHECK(prGpuDeviceIsComplete(f.device, fence));
    CHECK(f.words(output, 4) == Array<uint32_t>({0, 11, 9, 9}));
    prGpuPipelineRelease(f.device, pipeline);
    prGpuBufferRelease(f.device, output);
}

TEST_CASE("vulkan adopts an application's planar image, and shaders read each of its planes") {
    Fixture f;
    if (f.device == nullptr)
        return;
    const PrGpuFormat format = PrGpuFormat_Gbr8Biplanar420;
    if (!prGpuDeviceSupportsFormat(f.device, format, PrGpuTextureUsageFlag_Sampled))
        return;
    AppVulkan app(f.device);
    PrGpuNativeDevice native = prGpuDeviceNative(f.device);
    PFN_vkGetInstanceProcAddr getInstanceProcAddr =
        reinterpret_cast<PFN_vkGetInstanceProcAddr>(native.vulkan.getInstanceProcAddr);
    VkInstance instance = static_cast<VkInstance>(native.vulkan.instance);
    VkPhysicalDevice physical = static_cast<VkPhysicalDevice>(native.vulkan.physicalDevice);
    PFN_vkGetDeviceProcAddr get =
        reinterpret_cast<PFN_vkGetDeviceProcAddr>(getInstanceProcAddr(instance, "vkGetDeviceProcAddr"));
    PFN_vkGetPhysicalDeviceMemoryProperties memoryProperties =
        reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
            getInstanceProcAddr(instance, "vkGetPhysicalDeviceMemoryProperties"));
    PFN_vkCreateImage createImage = reinterpret_cast<PFN_vkCreateImage>(get(app.device, "vkCreateImage"));
    PFN_vkDestroyImage destroyImage = reinterpret_cast<PFN_vkDestroyImage>(get(app.device, "vkDestroyImage"));
    PFN_vkGetImageMemoryRequirements requirements = reinterpret_cast<PFN_vkGetImageMemoryRequirements>(get(app.device, "vkGetImageMemoryRequirements"));
    PFN_vkAllocateMemory allocateMemory = reinterpret_cast<PFN_vkAllocateMemory>(get(app.device, "vkAllocateMemory"));
    PFN_vkFreeMemory freeMemory = reinterpret_cast<PFN_vkFreeMemory>(get(app.device, "vkFreeMemory"));
    PFN_vkBindImageMemory bindMemory = reinterpret_cast<PFN_vkBindImageMemory>(get(app.device, "vkBindImageMemory"));
    PFN_vkCmdPipelineBarrier2 barrier = reinterpret_cast<PFN_vkCmdPipelineBarrier2>(get(app.device, "vkCmdPipelineBarrier2"));
    PFN_vkCmdCopyBufferToImage copy = reinterpret_cast<PFN_vkCmdCopyBufferToImage>(get(app.device, "vkCmdCopyBufferToImage"));

    // A 4 x 2 picture: luma 10 x + y, and one Cb and Cr pair of 100 and 101, then 102 and 103.
    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
    info.extent = VkExtent3D{4, 2, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage image = VK_NULL_HANDLE;
    REQUIRE(createImage(app.device, &info, nullptr, &image) == VK_SUCCESS);
    VkMemoryRequirements needs{};
    requirements(app.device, image, &needs);
    VkPhysicalDeviceMemoryProperties memory{};
    memoryProperties(physical, &memory);
    uint32_t type = 0;
    while (type < memory.memoryTypeCount && (needs.memoryTypeBits & (1u << type)) == 0)
        ++type;
    REQUIRE(type < memory.memoryTypeCount);
    VkMemoryAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocate.allocationSize = needs.size;
    allocate.memoryTypeIndex = type;
    VkDeviceMemory held = VK_NULL_HANDLE;
    REQUIRE(allocateMemory(app.device, &allocate, nullptr, &held) == VK_SUCCESS);
    REQUIRE(bindMemory(app.device, image, held, 0) == VK_SUCCESS);

    // The application fills each plane from a buffer of the device's, and leaves the image in the layout of shader
    // reads.
    uint8_t texels[12] = {0, 10, 20, 30, 1, 11, 21, 31, 100, 101, 102, 103};
    PrGpuBuffer staging = f.buffer(sizeof(texels), 0, PrGpuMemory_Upload);
    prMemCopy(prGpuBufferMap(f.device, staging), texels, sizeof(texels));
    PrGpuNativeBuffer stagingNative{};
    REQUIRE(prGpuBufferNative(f.device, staging, PrGpuNativeBufferKind_Vulkan, &stagingNative));
    VkCommandBuffer commandBuffer = app.begin();
    VkImageMemoryBarrier2 toCopy{};
    toCopy.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    toCopy.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    toCopy.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    toCopy.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    toCopy.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toCopy.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toCopy.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toCopy.image = image;
    toCopy.subresourceRange = VkImageSubresourceRange{
        VK_IMAGE_ASPECT_PLANE_0_BIT | VK_IMAGE_ASPECT_PLANE_1_BIT, 0, 1, 0, 1,
    };
    VkDependencyInfo dependency{};
    dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &toCopy;
    barrier(commandBuffer, &dependency);
    VkBufferImageCopy planes[2]{};
    planes[0].imageSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_PLANE_0_BIT, 0, 0, 1};
    planes[0].imageExtent = VkExtent3D{4, 2, 1};
    planes[1].bufferOffset = 8;
    planes[1].imageSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_PLANE_1_BIT, 0, 0, 1};
    planes[1].imageExtent = VkExtent3D{2, 1, 1};
    copy(commandBuffer, reinterpret_cast<VkBuffer>(stagingNative.vulkan), image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        2, planes);
    VkImageMemoryBarrier2 toRead = toCopy;
    toRead.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    toRead.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    toRead.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    toRead.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT;
    toRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toRead.newLayout = VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL;
    dependency.pImageMemoryBarriers = &toRead;
    barrier(commandBuffer, &dependency);
    PrGpuCommandsOptions options = prGpuCommandsOptionsDefault();
    PrGpuNativeCommands appCommands{.kind = PrGpuNativeCommandsKind_Vulkan, .vulkan = commandBuffer};
    options.native = &appCommands;
    PrGpuCommands* commands = nullptr;
    REQUIRE(prGpuCommandsBegin(f.device, &options, &commands));
    app.endBuffer(commandBuffer);
    prGpuDeviceWait(f.device, prGpuCommandsSubmit(commands));
    prGpuBufferRelease(f.device, staging);

    // The texture reads each plane through a texture of its own, in the plane's format and extent.
    PrGpuNativeTexture adopted{.kind = PrGpuNativeTextureKind_Vulkan, .vulkan = reinterpret_cast<uint64_t>(image)};
    PrGpuTextureDesc desc = prGpuTextureDesc2d(format, PrUVec2{4, 2}, PrGpuTextureUsageFlag_Sampled);
    bool released = false;
    PrGpuTexture texture{};
    REQUIRE(prGpuTextureAdopt(f.device, &adopted, &desc, [](void* context) { *static_cast<bool*>(context) = true; },
        &released, &texture) == PrStatus_Ok);
    PrGpuTexture luma = prGpuTexturePlane(f.device, texture, 0);
    PrGpuTexture chroma = prGpuTexturePlane(f.device, texture, 1);
    CHECK(prGpuTextureDesc(f.device, luma).format == PrGpuFormat_R8);
    CHECK(prGpuTextureExtent(f.device, chroma) == PrUVec2{2, 1});
    uint8_t read[8]{};
    gpuTextureRead(f.device, luma, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, PrPixels{read, 4, PrUVec2{4, 2}});
    CHECK(read[3] == 30);
    CHECK(read[4 + 2] == 21);
    gpuTextureRead(f.device, chroma, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, PrPixels{read, 4, PrUVec2{2, 1}});
    CHECK(read[0] == 100);
    CHECK(read[3] == 103);

    // The application's image goes back to it once the texture and the work that read it are done.
    prGpuTextureRelease(f.device, texture);
    prGpuDeviceWaitIdle(f.device);
    CHECK(released);
    destroyImage(app.device, image, nullptr);
    freeMemory(app.device, held, nullptr);
}

TEST_CASE("vulkan's device without bindless refuses an entry point that reaches a resource by handle, and runs the others") {
    Fixture f(true);
    if (f.device == nullptr)
        return;
    PrGpuDeviceInfo info = prGpuDeviceInfo(f.device);
    CHECK((info.features & PrGpuFeatureFlag_Bindless) == 0);
    CHECK(info.maxRwBufferSlots >= 4);
    PrGpuPipeline pipeline{};
    CHECK(prGpuPipelineCreateCompute(f.device, f.library, "fill", "fill", &pipeline) == PrStatus_NotSupported);
    CHECK(pipeline.id == 0);
    REQUIRE(prGpuPipelineCreateCompute(f.device, f.library, "slotFill", "slotFill", &pipeline) == PrStatus_Ok);
    PrGpuBuffer output = f.buffer(16, PrGpuBufferUsageFlag_Storage);
    PrGpuCommands* commands = nullptr;
    REQUIRE(prGpuCommandsBegin(f.device, nullptr, &commands));
    Push push{.count = 3, .scale = 11};
    prGpuCommandsSetPipeline(commands, pipeline);
    prGpuCommandsSetPush(commands, &push, sizeof(push));
    prGpuCommandsSetRwBuffer(commands, 0, output, 0);
    prGpuCommandsDispatch(commands, PrGpuExtent{1, 1, 1});
    prGpuDeviceWait(f.device, prGpuCommandsSubmit(commands));
    CHECK(f.words(output, 4) == Array<uint32_t>({0, 11, 22, 0}));

    // A pipeline whose entry points reach no resource draws as on any device.
    PrGpuPipeline upperHalf = f.upperHalf();
    PrGpuTexture target = f.target();
    REQUIRE(prGpuCommandsBegin(f.device, nullptr, &commands));
    prGpuCommandsTextureBarrier(commands, target, PrGpuSubresources{}, PrGpuAccessFlag_ShaderRead,
        PrGpuAccessFlag_ColorAttachment);
    PrGpuPassDesc desc = prGpuPassDescColor(target, PrGpuLoad_Clear, PrColor{});
    PrGpuPass* pass = prGpuPassBegin(commands, &desc);
    Uniforms uniforms{{1, 0, 0, 1}};
    prGpuCommandsSetPipeline(commands, upperHalf);
    prGpuCommandsSetUniforms(commands, &uniforms, sizeof(uniforms));
    prGpuPassDraw(pass, 4, 1, 0, 0);
    prGpuPassEnd(pass);
    prGpuCommandsTextureBarrier(commands, target, PrGpuSubresources{}, PrGpuAccessFlag_ColorAttachment,
        PrGpuAccessFlag_ShaderRead);
    gpuSubmitAndWait(commands);
    uint8_t texels[8 * 8 * 4];
    gpuTextureRead(f.device, target, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, PrPixels{texels, 32, {8, 8}});
    CHECK(texels[0] == 255);
    CHECK(texels[7 * 32] == 0);
    prGpuTextureRelease(f.device, target);
    prGpuPipelineRelease(f.device, upperHalf);
    prGpuBufferRelease(f.device, output);
    prGpuPipelineRelease(f.device, pipeline);
}

TEST_CASE("vulkan refuses an entry point that needs a feature that the device lacks, and runs the library's others") {
    Fixture f;
    if (f.device == nullptr)
        return;
    // The library's `traced` declares ray queries' capability. A device without them makes no module of it, which the
    // validation layer would report, and still makes pipelines of the library's other entry points.
    PrGpuShaderLibrary* library = nullptr;
    REQUIRE(prGpuShaderLibraryCreate(f.device, kTestGpuShaders, sizeof(kTestGpuShaders), &library) == PrStatus_Ok);
    PrGpuPipeline traced{};
    PrStatus status = prGpuPipelineCreateCompute(f.device, library, "traced", "traced", &traced);
    if ((prGpuDeviceInfo(f.device).features & PrGpuFeatureFlag_RayQuery) != 0) {
        CHECK(status == PrStatus_Ok);
        prGpuPipelineRelease(f.device, traced);
    } else {
        CHECK(status == PrStatus_NotSupported);
        CHECK(traced.id == 0);
    }
    PrGpuPipeline doubled{};
    status = prGpuPipelineCreateCompute(f.device, library, "doubled", "doubled", &doubled);
    CHECK(status == (f.bindless() ? PrStatus_Ok : PrStatus_NotSupported));
    if (status == PrStatus_Ok)
        prGpuPipelineRelease(f.device, doubled);
    prGpuShaderLibraryDestroy(library);
}

TEST_CASE("vulkan draws into the application's pass, and says which of the pass's state its draws changed") {
    Fixture f;
    if (f.device == nullptr)
        return;
    AppVulkan app(f.device);
    PrGpuTexture target = f.target();
    PrGpuPipeline pipeline = f.upperHalf();
    PrGpuBuffer readback = f.buffer(8 * 8 * 4, 0, PrGpuMemory_Readback);
    PrGpuNativeTexture image{};
    REQUIRE(prGpuTextureNative(f.device, target, PrGpuNativeTextureKind_Vulkan, &image));
    VkImageView view = app.view(reinterpret_cast<VkImage>(image.vulkan));

    VkCommandBuffer native = app.begin();
    PrGpuCommandsOptions options = prGpuCommandsOptionsDefault();
    PrGpuNativeCommands appCommands{.kind = PrGpuNativeCommandsKind_Vulkan, .vulkan = native};
    options.native = &appCommands;
    PrGpuCommands* commands = nullptr;
    REQUIRE(prGpuCommandsBegin(f.device, &options, &commands));
    prGpuCommandsTextureBarrier(commands, target, PrGpuSubresources{}, PrGpuAccessFlag_Discard,
        PrGpuAccessFlag_ColorAttachment);
    prGpuNativeStateSync(commands);

    // The application begins its pass, which clears the target to blue, and the device draws the upper half red into
    // it.
    VkRenderingAttachmentInfo attachment{};
    attachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    attachment.imageView = view;
    attachment.imageLayout = VkImageLayout(prGpuVulkanLayout(PrGpuAccessFlag_ColorAttachment));
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.clearValue.color = VkClearColorValue{{0, 0, 1, 1}};
    VkRenderingInfo rendering{};
    rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    rendering.renderArea = VkRect2D{{0, 0}, {8, 8}};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &attachment;
    app.cmdBeginRendering(native, &rendering);
    PrGpuPassDesc passDesc{};
    PrGpuNativeTarget appPass{.kind = PrGpuNativeTargetKind_Vulkan, .vulkan = {.commandBuffer = native}};
    passDesc.native = &appPass;
    passDesc.nativeFormats.colorCount = 1;
    passDesc.nativeFormats.color[0] = PrGpuFormat_Rgba8;
    passDesc.nativeFormats.samples = 1;
    passDesc.nativeFormats.viewCount = 1;
    passDesc.nativeExtent = PrUVec2{8, 8};
    PrGpuPass* pass = prGpuPassBegin(commands, &passDesc);
    Uniforms uniforms{.color = {1, 0, 0, 1}};
    prGpuCommandsSetPipeline(commands, pipeline);
    prGpuCommandsSetUniforms(commands, &uniforms, sizeof(uniforms));
    prGpuPassDraw(pass, 4, 1, 0, 0);
    PrGpuNativeStateFlags changed = prGpuNativeStateSync(commands);
    CHECK((changed & PrGpuNativeStateFlag_Pipeline) != 0);
    CHECK((changed & PrGpuNativeStateFlag_Viewport) != 0);
    CHECK((changed & PrGpuNativeStateFlag_Scissor) != 0);
    CHECK((changed & PrGpuNativeStateFlag_IndexBuffer) == 0);
    CHECK(prGpuNativeStateSync(commands) == 0);
    prGpuPassEnd(pass);
    app.cmdEndRendering(native);

    prGpuCommandsTextureBarrier(commands, target, PrGpuSubresources{}, PrGpuAccessFlag_ColorAttachment,
        PrGpuAccessFlag_CopyRead);
    PrGpuTextureRegion region = prGpuTextureRegion2d(PrUVec2{0, 0}, PrUVec2{8, 8});
    prGpuCommandsCopyTextureToBuffer(commands, target, &region, readback, 0, 32, 0);
    prGpuNativeStateSync(commands);
    app.endBuffer(native);
    prGpuDeviceWait(f.device, prGpuCommandsSubmit(commands));
    const uint32_t* pixels = static_cast<const uint32_t*>(prGpuBufferMap(f.device, readback));
    CHECK(pixels[0] == 0xff0000ffu);
    CHECK(pixels[7 * 8 + 7] == 0xffff0000u);
    app.destroyImageView(app.device, view, nullptr);
    prGpuBufferRelease(f.device, readback);
    prGpuPipelineRelease(f.device, pipeline);
    prGpuTextureRelease(f.device, target);
}

TEST_CASE("vulkan hands a native draw the pass's command buffer, and draws after it with its own state again") {
    Fixture f;
    if (f.device == nullptr)
        return;
    REQUIRE(prGpuDeviceHasNativeTarget(f.device, PrGpuNativeTargetKind_Vulkan));
    AppVulkan app(f.device);
    PrGpuTexture target = f.target();
    PrGpuPipeline pipeline = f.upperHalf();
    PrGpuCommands* commands = nullptr;
    REQUIRE(prGpuCommandsBegin(f.device, nullptr, &commands));
    prGpuCommandsTextureBarrier(commands, target, PrGpuSubresources{}, PrGpuAccessFlag_Discard,
        PrGpuAccessFlag_ColorAttachment);
    PrGpuPassDesc desc = prGpuPassDescColor(target, PrGpuLoad_Clear, PrColor{0, 0, 1, 1});
    PrGpuPass* pass = prGpuPassBegin(commands, &desc);

    // The native draw narrows the scissor to the left half, which the device's draw after it does not keep.
    struct Drawn {
        AppVulkan* app;
        bool drawn;
    } drawn{&app, false};
    prGpuPassNativeDraw(pass, PrGpuNativeTargetKind_Vulkan, [](void* context, const PrGpuNativeTarget* native) {
        const PrGpuNativeVulkanTarget& objects = native->vulkan;
        Drawn& d = *static_cast<Drawn*>(context);
        CHECK(objects.pipelineLayout != 0);
        VkRect2D left{{0, 0}, {4, 8}};
        d.app->cmdSetScissor(reinterpret_cast<VkCommandBuffer>(objects.commandBuffer), 0, 1, &left);
        d.drawn = true;
    }, &drawn);
    CHECK(drawn.drawn);
    Uniforms uniforms{.color = {1, 0, 0, 1}};
    prGpuCommandsSetPipeline(commands, pipeline);
    prGpuCommandsSetUniforms(commands, &uniforms, sizeof(uniforms));
    prGpuPassDraw(pass, 4, 1, 0, 0);
    prGpuPassEnd(pass);
    prGpuCommandsTextureBarrier(commands, target, PrGpuSubresources{}, PrGpuAccessFlag_ColorAttachment,
        PrGpuAccessFlag_CopyRead);
    prGpuDeviceWait(f.device, prGpuCommandsSubmit(commands));
    uint32_t pixels[8 * 8]{};
    gpuTextureRead(f.device, target, PrGpuAccessFlag_CopyRead, PrIVec2{0, 0},
        PrPixels{reinterpret_cast<uint8_t*>(pixels), 8 * 4, PrUVec2{8, 8}});
    CHECK(pixels[7] == 0xff0000ffu);
    CHECK(pixels[7 * 8] == 0xffff0000u);
    prGpuPipelineRelease(f.device, pipeline);
    prGpuTextureRelease(f.device, target);
}

#if defined(_WIN32)
TEST_CASE("vulkan presents frames to a window's swap chain, and resizes it") {
    Fixture f;
    if (f.device == nullptr)
        return;
    WNDCLASSW type{};
    type.lpfnWndProc = DefWindowProcW;
    type.hInstance = GetModuleHandleW(nullptr);
    type.lpszClassName = L"PrGpuVulkanTest";
    RegisterClassW(&type);
    // A popup window's client area is the whole window, so the surface's extent is the window's size.
    HWND window = CreateWindowExW(0, type.lpszClassName, L"Vulkan test", WS_POPUP, 0, 0, 320, 240, nullptr, nullptr,
        type.hInstance, nullptr);
    REQUIRE(window != nullptr);
    PrSurface surface{PrSurfaceKind_Hwnd, window};
    PrGpuSwapChainDesc desc{.intent = PrGpuSwapChainIntent_Sdr};
    PrGpuSwapChain* swapChain = nullptr;
    REQUIRE(prGpuSwapChainCreate(f.device, surface, &desc, &swapChain) == PrStatus_Ok);
    CHECK(prGpuSwapChainInfo(swapChain).space == PrColorSpace_Srgb);
    const PrUVec2 extents[] = {{320, 240}, {320, 240}, {200, 100}, {200, 100}, {200, 100}};
    for (PrUVec2 extent : extents) {
        SetWindowPos(window, nullptr, 0, 0, int(extent.x), int(extent.y), SWP_NOMOVE | SWP_NOZORDER);
        prGpuSwapChainWait(swapChain);
        PrGpuSwapChainFrame frame{};
        REQUIRE(prGpuSwapChainAcquire(swapChain, extent, &frame) == PrStatus_Ok);
        PrGpuTexture texture = frame.color;
        CHECK(prGpuTextureExtent(f.device, texture).x == extent.x);
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(f.device, nullptr, &commands));
        prGpuCommandsTextureBarrier(commands, texture, PrGpuSubresources{}, PrGpuAccessFlag_Discard,
            PrGpuAccessFlag_ColorAttachment);
        PrGpuPassDesc pass = prGpuPassDescColor(texture, PrGpuLoad_Clear, PrColor{0.2f, 0.4f, 0.6f, 1});
        prGpuPassEnd(prGpuPassBegin(commands, &pass));
        prGpuCommandsTextureBarrier(commands, texture, PrGpuSubresources{}, PrGpuAccessFlag_ColorAttachment,
            PrGpuAccessFlag_Present);
        prGpuSwapChainPresent(swapChain, commands);
        prGpuCommandsSubmit(commands);
    }
    prGpuDeviceWaitIdle(f.device);
    prGpuSwapChainDestroy(swapChain);
    DestroyWindow(window);
}
#endif
