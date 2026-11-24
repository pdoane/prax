// The tests of what only the Metal backend has: recording into the application's command buffers and passes. The
// interface's own tests run on Metal as well.

#include "pr/array.h"
#include "pr/atomic.h"
#include "pr/gpu_metal.h"
#include "pr/mem.h"
#include "pr/thread.h"

#include "gpu/backends/shared/src/gpu_shared_metal_display.h"
#include "gpu/tests/kTestGpuNativeShaders.h"
#include "tools/harness/harness_gpu.h"

#include "tools/harness/test.h"

using namespace harness;

#if TARGET_OS_OSX
#import <AppKit/AppKit.h>
#endif
#import <CoreVideo/CoreVideo.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

namespace pr_impl {

using namespace pr;

namespace {

// Metal's API validation, which every test of the binary runs under, as the Vulkan and D3D12 tests run under their
// validation layers. Metal reads the variable when it creates the first device, so it is set before main. A value that
// the environment gives is kept.
const int kValidation = setenv("MTL_DEBUG_LAYER", "1", 0);

// The root data of the test shaders, as test_gpu_native.slang declares it.
struct Push {
    uint32_t output;
    uint32_t count;
    uint32_t scale;
};

struct Uniforms {
    float color[4];
};

// A device on the system's default Metal device, and the test shaders. A test that finds no device that supports Metal
// 3 skips.
struct Fixture {
    PrGpuDevice* device = nullptr;
    PrGpuShaderLibrary* library = nullptr;

    Fixture() {
        PrGpuMetalOptions options = prGpuMetalOptionsDefault();
        options.validation = true;
        // Without a pool, the device's creation is done when the constructor returns.
        device = prGpuMetalCreate(&options);
        PrStatus status = prGpuDeviceLostStatus(device);
        if (status == PrStatus_NotSupported) {
            MESSAGE("no Metal device that supports Metal 3");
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
        prGpuDeviceDestroy(device);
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

// An application's own use of Metal on the device's queue: a command buffer that the device's submission commits.
struct AppMetal {
    id<MTLCommandBuffer> buffer;

    explicit AppMetal(PrGpuDevice* gpu) {
        buffer = [(__bridge id<MTLCommandQueue>)prGpuMetalQueue(gpu) commandBuffer];
    }
};

#if TARGET_OS_OSX

// Clears the swap chain's next drawable and presents it.
PrGpuFence presentFrame(PrGpuDevice* device, PrGpuSwapChain* swapChain) {
    PrGpuSwapChainFrame frame{};
    REQUIRE(prGpuSwapChainAcquire(swapChain, PrUVec2{32, 32}, &frame) == PrStatus_Ok);
    // A window's frame is one view of the whole texture, with no depth.
    CHECK(frame.viewCount == 1);
    CHECK(frame.views[0].viewport.right == 32);
    CHECK(frame.views[0].viewport.bottom == 32);
    CHECK(frame.views[0].layer == 0);
    CHECK(frame.depth.id == 0);
    PrGpuTexture texture = frame.color;
    PrGpuCommands* commands = nullptr;
    REQUIRE(prGpuCommandsBegin(device, nullptr, &commands));
    prGpuCommandsTextureBarrier(commands, texture, PrGpuSubresources{}, PrGpuAccessFlag_Discard,
        PrGpuAccessFlag_ColorAttachment);
    PrGpuPassDesc desc = prGpuPassDescColor(texture, PrGpuLoad_Clear, PrColor{0, 1, 0, 1});
    prGpuPassEnd(prGpuPassBegin(commands, &desc));
    prGpuCommandsTextureBarrier(commands, texture, PrGpuSubresources{}, PrGpuAccessFlag_ColorAttachment,
        PrGpuAccessFlag_Present);
    prGpuSwapChainPresent(swapChain, commands);
    return prGpuCommandsSubmit(commands);
}

#endif

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("metal records into the application's command buffer, around the application's own work, and submits it") {
    Fixture f;
    if (f.device == nullptr)
        return;
    AppMetal app(f.device);

    // An upload made before the submission is visible to all of the submission's work, including the work in the
    // application's native command buffer.
    PrGpuBuffer output = f.buffer(16, PrGpuBufferUsageFlag_Storage);
    PrGpuPipeline pipeline{};
    REQUIRE(prGpuPipelineCreateCompute(f.device, f.library, "slotFill", "slotFill", &pipeline) == PrStatus_Ok);
    PrGpuCommandsOptions options = prGpuCommandsOptionsDefault();
    options.native = (__bridge void*)app.buffer;
    PrGpuCommands* commands = nullptr;
    REQUIRE(prGpuCommandsBegin(f.device, &options, &commands));
    uint32_t seed[4] = {9, 9, 9, 9};
    prGpuBufferUpload(f.device, output, 0, seed, sizeof(seed));
    Push push{.count = 2, .scale = 11};
    prGpuCommandsSetPipeline(commands, pipeline);
    prGpuCommandsSetPush(commands, &push, sizeof(push));
    prGpuCommandsSetRwBuffer(commands, 0, output, 0);
    prGpuCommandsDispatch(commands, PrGpuExtent{1, 1, 1});
    // The device's state ends with its encoder, so the application sets nothing again.
    CHECK(prGpuNativeStateSync(commands) == 0);
    PrGpuFence fence = prGpuCommandsSubmit(commands);
    prGpuDeviceWait(f.device, fence);
    CHECK(prGpuDeviceIsComplete(f.device, fence));
    CHECK(f.words(output, 4) == Array<uint32_t>({0, 11, 9, 9}));
    prGpuPipelineRelease(f.device, pipeline);
    prGpuBufferRelease(f.device, output);
}

TEST_CASE("metal draws into the application's pass, and says which of the pass's state its draws changed") {
    Fixture f;
    if (f.device == nullptr)
        return;
    AppMetal app(f.device);
    PrGpuTexture target = f.target();
    PrGpuPipeline pipeline = f.upperHalf();

    PrGpuCommandsOptions options = prGpuCommandsOptionsDefault();
    options.native = (__bridge void*)app.buffer;
    PrGpuCommands* commands = nullptr;
    REQUIRE(prGpuCommandsBegin(f.device, &options, &commands));
    prGpuCommandsTextureBarrier(commands, target, PrGpuSubresources{}, PrGpuAccessFlag_Discard,
        PrGpuAccessFlag_ColorAttachment);
    prGpuNativeStateSync(commands);

    // The application begins its pass, which clears the target to blue, and the device draws the upper half red into
    // it.
    MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor new];
    void* native = nullptr;
    REQUIRE(prGpuTextureNative(f.device, target, PrGpuNativeKind_Metal, &native));
    rp.colorAttachments[0].texture = (__bridge id<MTLTexture>)native;
    rp.colorAttachments[0].loadAction = MTLLoadActionClear;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 1, 1);
    id<MTLRenderCommandEncoder> encoder = [app.buffer renderCommandEncoderWithDescriptor:rp];
    PrGpuPassDesc passDesc{};
    passDesc.native = (__bridge void*)encoder;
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
    CHECK((changed & PrGpuNativeStateFlag_Bindings) != 0);
    CHECK((changed & PrGpuNativeStateFlag_IndexBuffer) == 0);
    CHECK(prGpuNativeStateSync(commands) == 0);
    prGpuPassEnd(pass);
    [encoder endEncoding];

    prGpuCommandsTextureBarrier(commands, target, PrGpuSubresources{}, PrGpuAccessFlag_ColorAttachment,
        PrGpuAccessFlag_CopyRead);
    prGpuNativeStateSync(commands);
    prGpuDeviceWait(f.device, prGpuCommandsSubmit(commands));
    uint32_t pixels[8 * 8]{};
    gpuTextureRead(f.device, target, PrGpuAccessFlag_CopyRead, PrIVec2{0, 0},
        PrPixels{reinterpret_cast<uint8_t*>(pixels), 8 * 4, PrUVec2{8, 8}});
    CHECK(pixels[0] == 0xff0000ffu);
    CHECK(pixels[7 * 8 + 7] == 0xffff0000u);
    prGpuPipelineRelease(f.device, pipeline);
    prGpuTextureRelease(f.device, target);
}

TEST_CASE("metal hands a native draw the pass's encoder, and draws after it with its own state again") {
    Fixture f;
    if (f.device == nullptr)
        return;
    REQUIRE(prGpuDeviceHasNative(f.device, PrGpuNativeKind_Metal));
    PrGpuTexture target = f.target();
    PrGpuPipeline pipeline = f.upperHalf();
    PrGpuCommands* commands = nullptr;
    REQUIRE(prGpuCommandsBegin(f.device, nullptr, &commands));
    prGpuCommandsTextureBarrier(commands, target, PrGpuSubresources{}, PrGpuAccessFlag_Discard,
        PrGpuAccessFlag_ColorAttachment);
    PrGpuPassDesc desc = prGpuPassDescColor(target, PrGpuLoad_Clear, PrColor{0, 0, 1, 1});
    PrGpuPass* pass = prGpuPassBegin(commands, &desc);

    // The native draw narrows the scissor to the left half, which the device's draw after it does not keep.
    bool drawn = false;
    prGpuPassNativeDraw(pass, PrGpuNativeKind_Metal, [](void* context, const void* native) {
        const PrGpuMetalNativePass& objects = *static_cast<const PrGpuMetalNativePass*>(native);
        CHECK(objects.commandBuffer != nullptr);
        id<MTLRenderCommandEncoder> encoder = (__bridge id<MTLRenderCommandEncoder>)objects.encoder;
        [encoder setScissorRect:MTLScissorRect{0, 0, 4, 8}];
        *static_cast<bool*>(context) = true;
    }, &drawn);
    CHECK(drawn);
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

TEST_CASE("metal imports a CVPixelBuffer as a texture without copying it, and releases it once the texture is gone") {
    Fixture f;
    if (f.device == nullptr)
        return;
    REQUIRE(prGpuDeviceImportsInPlace(f.device, PrGpuImportKind_CoreVideo));
    // A buffer of 4 by 2 BGRA texels backed by an IOSurface, its first row blue and its second red.
    NSDictionary* attributes = @{
        (id)kCVPixelBufferIOSurfacePropertiesKey: @{},
        (id)kCVPixelBufferMetalCompatibilityKey: @YES,
    };
    CVPixelBufferRef buffer = nullptr;
    REQUIRE(CVPixelBufferCreate(kCFAllocatorDefault, 4, 2, kCVPixelFormatType_32BGRA,
        (__bridge CFDictionaryRef)attributes, &buffer) == kCVReturnSuccess);
    CVPixelBufferLockBaseAddress(buffer, 0);
    uint8_t* texels = static_cast<uint8_t*>(CVPixelBufferGetBaseAddress(buffer));
    size_t stride = CVPixelBufferGetBytesPerRow(buffer);
    for (uint32_t y = 0; y < 2; ++y) {
        for (uint32_t x = 0; x < 4; ++x) {
            const uint8_t bgra[4] = {uint8_t(y == 0 ? 255 : 0), 0, uint8_t(y == 1 ? 255 : 0), 255};
            prMemCopy(texels + y * stride + x * 4, bgra, 4);
        }
    }
    CVPixelBufferUnlockBaseAddress(buffer, 0);

    bool released = false;
    PrGpuImport image{.kind = PrGpuImportKind_CoreVideo, .handle = buffer};
    PrGpuTexture texture{};
    REQUIRE(prGpuTextureImport(f.device, &image, [](void* context) { *static_cast<bool*>(context) = true; },
        &released, &texture) == PrStatus_Ok);
    CVPixelBufferRelease(buffer);
    PrGpuTextureDesc desc = prGpuTextureDesc(f.device, texture);
    CHECK(desc.format == PrGpuFormat_Bgra8);
    CHECK(desc.extent.width == 4);
    CHECK(desc.extent.height == 2);
    uint32_t read[4 * 2]{};
    gpuTextureRead(f.device, texture, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0},
        PrPixels{reinterpret_cast<uint8_t*>(read), 4 * 4, PrUVec2{4, 2}});
    CHECK(read[0] == 0xff0000ffu);
    CHECK(read[4] == 0xffff0000u);
    CHECK(!released);
    prGpuTextureRelease(f.device, texture);
    prGpuDeviceWaitIdle(f.device);
    CHECK(released);
}

TEST_CASE("metal frees the staging of an upload once the upload's work is done") {
    Fixture f;
    if (f.device == nullptr)
        return;
    // Each upload is larger than a staging block of the standard size, so it takes a block of its own, which the device
    // frees and does not reuse.
    constexpr uint32_t kSide = 2048;
    constexpr uint32_t kUploads = 16;
    constexpr NSUInteger kUploadBytes = NSUInteger(kSide) * kSide * 4;
    Array<uint8_t> texels(kUploadBytes);
    prMemZero(texels.data(), kUploadBytes);
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{kSide, kSide}, PrGpuTextureUsageFlag_Sampled);
    PrGpuTexture texture{};
    REQUIRE(prGpuTextureCreate(f.device, &desc, &texture) == PrStatus_Ok);
    PrGpuTextureRegion region = prGpuTextureRegion2d(PrUVec2{0, 0}, PrUVec2{kSide, kSide});
    id<MTLDevice> device = (__bridge id<MTLDevice>)prGpuMetalDevice(f.device);
    prGpuTextureUpload(f.device, texture, &region, texels.data(), kSide * 4, 0);
    prGpuDeviceWaitIdle(f.device);
    NSUInteger before = device.currentAllocatedSize;
    for (uint32_t i = 0; i < kUploads; ++i) {
        prGpuTextureUpload(f.device, texture, &region, texels.data(), kSide * 4, 0);
        prGpuDeviceWaitIdle(f.device);
    }
    NSUInteger after = device.currentAllocatedSize;
    // A device that kept each upload's staging would hold sixteen blocks more.
    CHECK(after < before + 2 * kUploadBytes);
    prGpuTextureRelease(f.device, texture);
}

TEST_CASE("metal uploads while the queue is full and the handler of a completed command buffer frees a buffer") {
    Fixture f;
    if (f.device == nullptr)
        return;
    // The most command buffers that a queue holds incomplete, as MTLCommandQueue has by default.
    constexpr uint32_t kQueueMost = 64;
    struct Held {
        PrGpuDevice* device;
        PrGpuBuffer buffer;
        Atomic<bool> reading;   // the read's handler runs, and holds the handlers after it
        Atomic<bool> released;  // the read's handler may return
        Atomic<bool> uploaded;
    } held{f.device, f.buffer(16, PrGpuBufferUsageFlag_Storage)};
    PrGpuTexture texture = f.target();
    // No batch of uploads is open, so the upload opens one, which takes a new command buffer of the queue.
    prGpuDeviceWaitIdle(f.device);
    Array<PrGpuCommands*> incomplete;
    for (uint32_t i = 0; i + 1 < kQueueMost; ++i) {
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(f.device, nullptr, &commands));
        incomplete.push(commands);
    }
    // The last place is a read's, whose handler waits. Its command buffer is incomplete until the handlers after it,
    // which free the read's buffer, return.
    PrGpuCommands* read = nullptr;
    REQUIRE(prGpuCommandsBegin(f.device, nullptr, &read));
    prGpuCommandsReadTexture(read, texture, PrGpuAccessFlag_ShaderRead, [](void* context, PrPixelView) {
        Held& h = *static_cast<Held*>(context);
        h.reading.store(true);
        while (!h.released.load())
            prThreadSleep(1);
    }, &held);
    prGpuCommandsSubmit(read);
    while (!held.reading.load())
        prThreadSleep(1);
    PrThread uploader;
    prThreadStart(&uploader, [](void* context) {
        Held& h = *static_cast<Held*>(context);
        const uint32_t words[4] = {1, 2, 3, 4};
        prGpuBufferUpload(h.device, h.buffer, 0, words, sizeof words);
        h.uploaded.store(true);
    }, &held);
    // The upload waits for a place in the queue, and the read's handler returns meanwhile.
    prThreadSleep(100);
    held.released.store(true);
    for (uint32_t waited = 0; waited < 5000 && !held.uploaded.load(); ++waited)
        prThreadSleep(1);
    if (!held.uploaded.load())
        PR_FATAL("an upload that waits for the queue holds what the handlers of completed command buffers take");
    prThreadJoin(&uploader);
    for (PrGpuCommands* commands : incomplete)
        prGpuCommandsSubmit(commands);
    prGpuDeviceWaitIdle(f.device);
    CHECK(f.words(held.buffer, 4) == Array<uint32_t>({1, 2, 3, 4}));
    prGpuBufferRelease(f.device, held.buffer);
    prGpuTextureRelease(f.device, texture);
}

#if TARGET_OS_OSX

TEST_CASE("metal presents frames, with the transaction always unless threaded") {
    Fixture f;
    if (f.device == nullptr)
        return;
    @autoreleasepool {
        NSView* view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 32, 32)];
        PrSurface surface{PrSurfaceKind_NsView, (__bridge void*)view};
        PrGpuSwapChainDesc desc{.intent = PrGpuSwapChainIntent_Sdr};
        PrGpuSwapChain* transactional = nullptr;
        REQUIRE(prGpuSwapChainCreate(f.device, &surface, &desc, &transactional) == PrStatus_Ok);
        CAMetalLayer* layer = (CAMetalLayer*)view.layer;
        CHECK(layer.presentsWithTransaction);
        for (int frame = 0; frame < 4; ++frame) {
            PrGpuFence fence = presentFrame(f.device, transactional);
            CHECK(layer.presentsWithTransaction == true);
            prGpuDeviceWait(f.device, fence);
        }
        prGpuSwapChainDestroy(transactional);

        NSView* threadedView = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 32, 32)];
        PrSurface threadedSurface{PrSurfaceKind_NsView, (__bridge void*)threadedView};
        desc.flags = PrGpuSwapChainFlag_Threaded;
        PrGpuSwapChain* threaded = nullptr;
        REQUIRE(prGpuSwapChainCreate(f.device, &threadedSurface, &desc, &threaded) == PrStatus_Ok);
        CAMetalLayer* threadedLayer = (CAMetalLayer*)threadedView.layer;
        for (int frame = 0; frame < 4; ++frame) {
            PrGpuFence fence = presentFrame(f.device, threaded);
            CHECK_FALSE(threadedLayer.presentsWithTransaction);
            prGpuDeviceWait(f.device, fence);
        }
        prGpuSwapChainDestroy(threaded);
    }
}

TEST_CASE("metal's swap chain waits for the display, or tears where it is asked to, and has no mode that replaces a frame") {
    Fixture f;
    if (f.device == nullptr)
        return;
    @autoreleasepool {
        struct Case {
            PrGpuSwapChainSync asked;
            PrGpuSwapChainSync given;
        };
        const Case cases[] = {
            {PrGpuSwapChainSync_Vsync, PrGpuSwapChainSync_Vsync},
            {PrGpuSwapChainSync_Latest, PrGpuSwapChainSync_Vsync},
            {PrGpuSwapChainSync_Immediate, PrGpuSwapChainSync_Immediate},
        };
        for (const Case& c : cases) {
            NSView* view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 32, 32)];
            PrSurface surface{PrSurfaceKind_NsView, (__bridge void*)view};
            PrGpuSwapChainDesc desc{.intent = PrGpuSwapChainIntent_Sdr, .sync = c.asked};
            PrGpuSwapChain* swapChain = nullptr;
            REQUIRE(prGpuSwapChainCreate(f.device, &surface, &desc, &swapChain) == PrStatus_Ok);
            CHECK(prGpuSwapChainInfo(swapChain).sync == c.given);
            CAMetalLayer* layer = (CAMetalLayer*)view.layer;
            CHECK(layer.displaySyncEnabled == (c.given == PrGpuSwapChainSync_Vsync));
            prGpuDeviceWait(f.device, presentFrame(f.device, swapChain));
            prGpuSwapChainDestroy(swapChain);
        }
    }
}

TEST_CASE("metal captures a frame into the swap chain's own texture, from a view with no window to show it") {
    Fixture f;
    if (f.device == nullptr)
        return;
    @autoreleasepool {
        // The view is in no window, so its layer shows nothing, as while the display sleeps.
        NSView* view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 32, 32)];
        PrSurface surface{PrSurfaceKind_NsView, (__bridge void*)view};
        PrGpuSwapChainDesc desc{.intent = PrGpuSwapChainIntent_Sdr};
        PrGpuSwapChain* swapChain = nullptr;
        REQUIRE(prGpuSwapChainCreate(f.device, &surface, &desc, &swapChain) == PrStatus_Ok);
        CAMetalLayer* layer = (CAMetalLayer*)view.layer;
        CHECK(layer.framebufferOnly);

        struct Captured {
            uint32_t calls = 0;
            PrGpuFormat format = PrGpuFormat_None;
            PrUVec2 extent{};
            uint8_t first[4] = {};
        } captured;
        prGpuSwapChainRequestCapture(swapChain, [](void* PR_NULLABLE context, PrPixelView texels, PrGpuFormat format) {
            Captured& c = *static_cast<Captured*>(context);
            ++c.calls;
            c.format = format;
            c.extent = texels.extent;
            if (texels.data != nullptr)
                prMemCopy(c.first, texels.data, 4);
        }, &captured);
        PrGpuSwapChainFrame frame{};
        REQUIRE(prGpuSwapChainAcquire(swapChain, PrUVec2{24, 16}, &frame) == PrStatus_Ok);
        PrGpuTexture texture = frame.color;
        CHECK(prGpuTextureDesc(f.device, texture).format == prGpuSwapChainInfo(swapChain).format);
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(f.device, nullptr, &commands));
        prGpuCommandsTextureBarrier(commands, texture, PrGpuSubresources{}, PrGpuAccessFlag_Discard,
            PrGpuAccessFlag_ColorAttachment);
        PrGpuPassDesc pass = prGpuPassDescColor(texture, PrGpuLoad_Clear, PrColor{0, 1, 0, 1});
        prGpuPassEnd(prGpuPassBegin(commands, &pass));
        prGpuCommandsTextureBarrier(commands, texture, PrGpuSubresources{}, PrGpuAccessFlag_ColorAttachment,
            PrGpuAccessFlag_Present);
        prGpuSwapChainPresent(swapChain, commands);
        prGpuDeviceWait(f.device, prGpuCommandsSubmit(commands));
        prGpuDeviceWaitIdle(f.device);
        CHECK(captured.calls == 1);
        CHECK(captured.format == PrGpuFormat_Bgra8);
        CHECK(captured.extent.x == 24);
        CHECK(captured.extent.y == 16);
        CHECK(captured.first[0] == 0);
        CHECK(captured.first[1] == 255);
        CHECK(captured.first[2] == 0);
        CHECK(captured.first[3] == 255);

        // A request that no frame took calls nothing once it is cancelled.
        prGpuSwapChainRequestCapture(swapChain, [](void* PR_NULLABLE context, PrPixelView, PrGpuFormat) {
            ++static_cast<Captured*>(context)->calls;
        }, &captured);
        prGpuSwapChainCancelCapture(swapChain);
        prGpuDeviceWaitIdle(f.device);
        CHECK(captured.calls == 1);
        prGpuSwapChainDestroy(swapChain);
    }
}

#endif

TEST_CASE("metal chooses half floats for HDR on a display that shows past SDR white, and for wide gamut on one past sRGB") {
    const PrGpuSwapChainInfo kSdr{PrGpuFormat_Bgra8, PrColorSpace_Srgb};
    const PrGpuSwapChainInfo kExtended{PrGpuFormat_Rgba16F, PrColorSpace_Srgb};
    struct Case {
        PrGpuSwapChainIntent intent;
        float potentialHeadroom;
        PrColorSpace gamut;
        PrGpuSwapChainInfo expected;
    };
    const Case cases[] = {
        {PrGpuSwapChainIntent_Sdr, 1, PrColorSpace_Srgb, kSdr},
        {PrGpuSwapChainIntent_Sdr, 16, PrColorSpace_DisplayP3, kSdr},
        {PrGpuSwapChainIntent_Hdr, 1, PrColorSpace_Srgb, kSdr},
        {PrGpuSwapChainIntent_Hdr, 2, PrColorSpace_Srgb, kExtended},
        {PrGpuSwapChainIntent_Hdr, 1, PrColorSpace_DisplayP3, kSdr},
        {PrGpuSwapChainIntent_Hdr, 16, PrColorSpace_DisplayP3, kExtended},
        {PrGpuSwapChainIntent_WideGamut, 1, PrColorSpace_Srgb, kSdr},
        {PrGpuSwapChainIntent_WideGamut, 16, PrColorSpace_Srgb, kSdr},
        {PrGpuSwapChainIntent_WideGamut, 1, PrColorSpace_DisplayP3, kExtended},
        {PrGpuSwapChainIntent_WideGamut, 16, PrColorSpace_Rec2020, kExtended},
    };
    for (const Case& c : cases) {
        PrGpuSwapChainInfo info = gpuMetalSwapChainInfoFromDisplay(c.intent, GpuMetalDisplay{c.potentialHeadroom, c.gamut});
        CAPTURE(c.intent);
        CAPTURE(c.potentialHeadroom);
        CAPTURE(c.gamut);
        CHECK(info.format == c.expected.format);
        CHECK(info.space == c.expected.space);
    }
}

#if TARGET_OS_OSX

TEST_CASE("metal's HDR swap chain reports what its layer and its textures hold, for the display that shows it") {
    Fixture f;
    if (f.device == nullptr)
        return;
    @autoreleasepool {
        // A view outside a window is shown on the main screen.
        NSView* view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 32, 32)];
        PrSurface surface{PrSurfaceKind_NsView, (__bridge void*)view};
        PrGpuSwapChainDesc desc{.intent = PrGpuSwapChainIntent_Hdr};
        PrGpuSwapChain* swapChain = nullptr;
        REQUIRE(prGpuSwapChainCreate(f.device, &surface, &desc, &swapChain) == PrStatus_Ok);
        NSScreen* screen = NSScreen.mainScreen;
        bool beyondSdr = screen != nil && screen.maximumPotentialExtendedDynamicRangeColorComponentValue > 1;
        CAMetalLayer* layer = (CAMetalLayer*)view.layer;
        for (int frame = 0; frame < 2; ++frame) {
            PrGpuSwapChainFrame acquired{};
            REQUIRE(prGpuSwapChainAcquire(swapChain, PrUVec2{32, 32}, &acquired) == PrStatus_Ok);
            PrGpuTexture texture = acquired.color;
            PrGpuSwapChainInfo info = prGpuSwapChainInfo(swapChain);
            CHECK(info.format == (beyondSdr ? PrGpuFormat_Rgba16F : PrGpuFormat_Bgra8));
            CHECK(info.space == PrColorSpace_Srgb);
            CHECK(prGpuTextureDesc(f.device, texture).format == info.format);
            CHECK(layer.pixelFormat == (beyondSdr ? MTLPixelFormatRGBA16Float : MTLPixelFormatBGRA8Unorm));
            CHECK(layer.wantsExtendedDynamicRangeContent == beyondSdr);
            PrGpuCommands* commands = nullptr;
            REQUIRE(prGpuCommandsBegin(f.device, nullptr, &commands));
            prGpuCommandsTextureBarrier(commands, texture, PrGpuSubresources{}, PrGpuAccessFlag_Discard,
                PrGpuAccessFlag_ColorAttachment);
            PrGpuPassDesc pass = prGpuPassDescColor(texture, PrGpuLoad_Clear, PrColor{0, 1, 0, 1});
            prGpuPassEnd(prGpuPassBegin(commands, &pass));
            prGpuCommandsTextureBarrier(commands, texture, PrGpuSubresources{}, PrGpuAccessFlag_ColorAttachment,
                PrGpuAccessFlag_Present);
            prGpuSwapChainPresent(swapChain, commands);
            prGpuDeviceWait(f.device, prGpuCommandsSubmit(commands));
        }
        prGpuSwapChainDestroy(swapChain);
    }
}

#endif
