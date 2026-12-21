// The tests of what only the Direct3D 12 backend has: recording into the application's command lists and passes. The
// interface's own tests run on Direct3D 12 as well.

#include "pr/array.h"
#include "pr/gpu_d3d12.h"
#include "pr/mem.h"

#include "gpu/tests/kTestGpuNativeShaders.h"
#include "tools/harness/harness_gpu.h"

#include "tools/harness/test.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>

using namespace harness;

namespace pr_impl {

using namespace pr;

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

// A device on the system's high-performance adapter, with the debug layer where it is installed, and the test shaders.
// A test that finds no adapter with the features that the backend needs skips.
struct Fixture {
    PrGpuDevice* device = nullptr;
    PrGpuShaderLibrary* library = nullptr;

    Fixture() {
        PrGpuD3d12Options options = prGpuD3d12OptionsDefault();
        options.validation = true;
        // Without a pool, the device's creation is done when the constructor returns.
        device = prGpuD3d12Create(&options);
        PrStatus status = prGpuDeviceLostStatus(device);
        if (status == PrStatus_NotSupported) {
            MESSAGE("no Direct3D 12 adapter with the features that the backend needs");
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

// An application's own use of Direct3D 12 on the device's ID3D12Device: a command list that it opens and closes, and a
// render target view of the texture that it renders into.
struct AppD3d12 {
    ID3D12Device4* device = nullptr;
    ID3D12CommandAllocator* allocator = nullptr;
    ID3D12GraphicsCommandList7* list = nullptr;
    ID3D12DescriptorHeap* targets = nullptr;

    explicit AppD3d12(PrGpuDevice* gpu) {
        ID3D12Device* base = static_cast<ID3D12Device*>(prGpuDeviceNative(gpu).d3d12.device);
        REQUIRE(SUCCEEDED(base->QueryInterface(IID_PPV_ARGS(&device))));
        REQUIRE(SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))));
        REQUIRE(SUCCEEDED(device->CreateCommandList1(0, D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_LIST_FLAG_NONE,
            IID_PPV_ARGS(&list))));
        REQUIRE(SUCCEEDED(list->Reset(allocator, nullptr)));
        D3D12_DESCRIPTOR_HEAP_DESC heap{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1};
        REQUIRE(SUCCEEDED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&targets))));
    }

    ~AppD3d12() {
        targets->Release();
        list->Release();
        allocator->Release();
        device->Release();
    }

    // Returns a render target view of a texture, in the application's heap.
    D3D12_CPU_DESCRIPTOR_HANDLE view(ID3D12Resource* texture) {
        D3D12_CPU_DESCRIPTOR_HANDLE handle = targets->GetCPUDescriptorHandleForHeapStart();
        device->CreateRenderTargetView(texture, nullptr, handle);
        return handle;
    }
};

// Returns the texture's ID3D12Resource, its native object.
ID3D12Resource* nativeResource(PrGpuDevice* device, PrGpuTexture texture) {
    PrGpuNativeTexture resource{};
    REQUIRE(prGpuTextureNative(device, texture, PrGpuNativeTextureKind_D3d12, &resource));
    return static_cast<ID3D12Resource*>(resource.d3d12);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("d3d12 records into the application's command list, around the application's own work, and submits it") {
    Fixture f;
    if (f.device == nullptr)
        return;
    AppD3d12 app(f.device);

    // An upload made before the submission is visible to all of the submission's work, including the work in the
    // application's native command list.
    PrGpuBuffer output = f.buffer(16, PrGpuBufferUsageFlag_Storage);
    PrGpuPipeline pipeline{};
    REQUIRE(prGpuPipelineCreateCompute(f.device, f.library, "fill", nullptr, "fill", &pipeline) == PrStatus_Ok);
    PrGpuCommandsOptions options = prGpuCommandsOptionsDefault();
    PrGpuNativeCommands appCommands{.kind = PrGpuNativeCommandsKind_D3d12, .d3d12 = app.list};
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
    CHECK((changed & PrGpuNativeStateFlag_Bindings) != 0);
    CHECK((changed & PrGpuNativeStateFlag_Pipeline) != 0);
    CHECK((changed & PrGpuNativeStateFlag_Push) != 0);
    REQUIRE(SUCCEEDED(app.list->Close()));
    PrGpuFence fence = prGpuCommandsSubmit(commands);
    prGpuDeviceWait(f.device, fence);
    CHECK(prGpuDeviceIsComplete(f.device, fence));
    CHECK(f.words(output, 4) == Array<uint32_t>({0, 11, 9, 9}));
    prGpuPipelineRelease(f.device, pipeline);
    prGpuBufferRelease(f.device, output);
}

TEST_CASE("d3d12 adopts an application's planar resource, and shaders read each of its planes") {
    Fixture f;
    if (f.device == nullptr)
        return;
    const PrGpuFormat format = PrGpuFormat_Gbr8Biplanar420;
    if (!prGpuDeviceSupportsFormat(f.device, format, PrGpuTextureUsageFlag_Sampled))
        return;
    AppD3d12 app(f.device);
    ID3D12Device10* device = nullptr;
    REQUIRE(SUCCEEDED(app.device->QueryInterface(IID_PPV_ARGS(&device))));

    // A 4 x 2 picture: luma 10 x + y, and one Cb and Cr pair of 100 and 101, then 102 and 103.
    D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC1 rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = 4;
    rd.Height = 2;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_NV12;
    rd.SampleDesc.Count = 1;
    ID3D12Resource* picture = nullptr;
    REQUIRE(SUCCEEDED(device->CreateCommittedResource3(&heap, D3D12_HEAP_FLAG_NONE, &rd,
        D3D12_BARRIER_LAYOUT_COPY_DEST, nullptr, nullptr, 0, nullptr, IID_PPV_ARGS(&picture))));

    // The application fills each plane from a buffer of the device's, at the planes' footprints, and leaves the
    // resource in the layout of shader reads.
    D3D12_RESOURCE_DESC described = picture->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprints[2]{};
    UINT rows[2]{};
    UINT64 rowBytes[2]{};
    UINT64 total = 0;
    device->GetCopyableFootprints(&described, 0, 2, 0, footprints, rows, rowBytes, &total);
    D3D12_HEAP_PROPERTIES upload{.Type = D3D12_HEAP_TYPE_UPLOAD};
    D3D12_RESOURCE_DESC bufferDesc{};
    bufferDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bufferDesc.Width = total;
    bufferDesc.Height = 1;
    bufferDesc.DepthOrArraySize = 1;
    bufferDesc.MipLevels = 1;
    bufferDesc.SampleDesc.Count = 1;
    bufferDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* staging = nullptr;
    REQUIRE(SUCCEEDED(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &bufferDesc,
        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&staging))));
    uint8_t* mapped = nullptr;
    REQUIRE(SUCCEEDED(staging->Map(0, nullptr, reinterpret_cast<void**>(&mapped))));
    const uint8_t luma[2][4] = {{0, 10, 20, 30}, {1, 11, 21, 31}};
    for (uint32_t y = 0; y < 2; ++y)
        prMemCopy(mapped + footprints[0].Offset + y * footprints[0].Footprint.RowPitch, luma[y], 4);
    const uint8_t chroma[4] = {100, 101, 102, 103};
    prMemCopy(mapped + footprints[1].Offset, chroma, 4);
    staging->Unmap(0, nullptr);
    for (UINT plane = 0; plane < 2; ++plane) {
        D3D12_TEXTURE_COPY_LOCATION from{};
        from.pResource = staging;
        from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        from.PlacedFootprint = footprints[plane];
        D3D12_TEXTURE_COPY_LOCATION to{};
        to.pResource = picture;
        to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        to.SubresourceIndex = plane;
        app.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    }
    D3D12_TEXTURE_BARRIER toRead{};
    toRead.SyncBefore = D3D12_BARRIER_SYNC_COPY;
    toRead.SyncAfter = D3D12_BARRIER_SYNC_NONE;
    toRead.AccessBefore = D3D12_BARRIER_ACCESS_COPY_DEST;
    toRead.AccessAfter = D3D12_BARRIER_ACCESS_NO_ACCESS;
    toRead.LayoutBefore = D3D12_BARRIER_LAYOUT_COPY_DEST;
    toRead.LayoutAfter = D3D12_BARRIER_LAYOUT_SHADER_RESOURCE;
    toRead.pResource = picture;
    toRead.Subresources.IndexOrFirstMipLevel = 0xffffffff;
    D3D12_BARRIER_GROUP group{};
    group.Type = D3D12_BARRIER_TYPE_TEXTURE;
    group.NumBarriers = 1;
    group.pTextureBarriers = &toRead;
    app.list->Barrier(1, &group);
    PrGpuCommandsOptions options = prGpuCommandsOptionsDefault();
    PrGpuNativeCommands appCommands{.kind = PrGpuNativeCommandsKind_D3d12, .d3d12 = app.list};
    options.native = &appCommands;
    PrGpuCommands* commands = nullptr;
    REQUIRE(prGpuCommandsBegin(f.device, &options, &commands));
    REQUIRE(SUCCEEDED(app.list->Close()));
    prGpuDeviceWait(f.device, prGpuCommandsSubmit(commands));
    staging->Release();

    // The texture reads each plane through a texture of its own, in the plane's format and extent.
    PrGpuNativeTexture adopted{.kind = PrGpuNativeTextureKind_D3d12, .d3d12 = picture};
    PrGpuTextureDesc desc = prGpuTextureDesc2d(format, PrUVec2{4, 2}, PrGpuTextureUsageFlag_Sampled);
    bool released = false;
    PrGpuTexture texture{};
    REQUIRE(prGpuTextureAdopt(f.device, &adopted, &desc, [](void* context) { *static_cast<bool*>(context) = true; },
        &released, &texture) == PrStatus_Ok);
    // The device holds a reference of its own.
    picture->Release();
    PrGpuTexture lumaPlane = prGpuTexturePlane(f.device, texture, 0);
    PrGpuTexture chromaPlane = prGpuTexturePlane(f.device, texture, 1);
    CHECK(prGpuTextureDesc(f.device, lumaPlane).format == PrGpuFormat_R8);
    CHECK(prGpuTextureExtent(f.device, chromaPlane) == PrUVec2{2, 1});
    uint8_t read[8]{};
    gpuTextureRead(f.device, lumaPlane, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, PrPixels{read, 4, PrUVec2{4, 2}});
    CHECK(read[3] == 30);
    CHECK(read[4 + 2] == 21);
    gpuTextureRead(f.device, chromaPlane, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, PrPixels{read, 4, PrUVec2{2, 1}});
    CHECK(read[0] == 100);
    CHECK(read[3] == 103);

    prGpuTextureRelease(f.device, texture);
    prGpuDeviceWaitIdle(f.device);
    CHECK(released);
    device->Release();
}

TEST_CASE("d3d12 draws into the application's pass, and says which of the pass's state its draws changed") {
    Fixture f;
    if (f.device == nullptr)
        return;
    AppD3d12 app(f.device);
    PrGpuTexture target = f.target();
    PrGpuPipeline pipeline = f.upperHalf();
    D3D12_CPU_DESCRIPTOR_HANDLE view = app.view(nativeResource(f.device, target));

    PrGpuCommandsOptions options = prGpuCommandsOptionsDefault();
    PrGpuNativeCommands appCommands{.kind = PrGpuNativeCommandsKind_D3d12, .d3d12 = app.list};
    options.native = &appCommands;
    PrGpuCommands* commands = nullptr;
    REQUIRE(prGpuCommandsBegin(f.device, &options, &commands));
    prGpuCommandsTextureBarrier(commands, target, PrGpuSubresources{}, PrGpuAccessFlag_Discard,
        PrGpuAccessFlag_ColorAttachment);
    prGpuNativeStateSync(commands);

    // The application sets its render target and clears it to blue, and the device draws the upper half red into it.
    const float blue[4] = {0, 0, 1, 1};
    app.list->OMSetRenderTargets(1, &view, FALSE, nullptr);
    app.list->ClearRenderTargetView(view, blue, 0, nullptr);
    D3D12_VIEWPORT viewport{.Width = 8, .Height = 8, .MaxDepth = 1};
    D3D12_RECT scissor{.right = 8, .bottom = 8};
    app.list->RSSetViewports(1, &viewport);
    app.list->RSSetScissorRects(1, &scissor);
    PrGpuPassDesc passDesc{};
    PrGpuNativeTarget appPass{.kind = PrGpuNativeTargetKind_D3d12, .d3d12 = {.commandList = app.list}};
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
    CHECK((changed & PrGpuNativeStateFlag_Bindings) != 0);
    CHECK((changed & PrGpuNativeStateFlag_IndexBuffer) == 0);
    CHECK(prGpuNativeStateSync(commands) == 0);
    prGpuPassEnd(pass);

    prGpuCommandsTextureBarrier(commands, target, PrGpuSubresources{}, PrGpuAccessFlag_ColorAttachment,
        PrGpuAccessFlag_CopyRead);
    prGpuNativeStateSync(commands);
    REQUIRE(SUCCEEDED(app.list->Close()));
    prGpuDeviceWait(f.device, prGpuCommandsSubmit(commands));
    uint32_t pixels[8 * 8]{};
    gpuTextureRead(f.device, target, PrGpuAccessFlag_CopyRead, PrIVec2{0, 0},
        PrPixels{reinterpret_cast<uint8_t*>(pixels), 8 * 4, PrUVec2{8, 8}});
    CHECK(pixels[0] == 0xff0000ffu);
    CHECK(pixels[7 * 8 + 7] == 0xffff0000u);
    prGpuPipelineRelease(f.device, pipeline);
    prGpuTextureRelease(f.device, target);
}

TEST_CASE("d3d12 hands a native draw the pass's command list, and draws after it with its own state again") {
    Fixture f;
    if (f.device == nullptr)
        return;
    REQUIRE(prGpuDeviceHasNativeTarget(f.device, PrGpuNativeTargetKind_D3d12));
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
    prGpuPassNativeDraw(pass, PrGpuNativeTargetKind_D3d12, [](void* context, const PrGpuNativeTarget* native) {
        const PrGpuNativeD3d12Target& objects = native->d3d12;
        D3D12_RECT left{0, 0, 4, 8};
        static_cast<ID3D12GraphicsCommandList7*>(objects.commandList)->RSSetScissorRects(1, &left);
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
