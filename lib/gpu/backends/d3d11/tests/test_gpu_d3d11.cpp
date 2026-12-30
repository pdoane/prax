// The tests of what only the Direct3D 11 backend does: a device of slots alone, which refuses the entry points that
// reach resources by handle, and hands out its Direct3D 11 objects. The interface's own tests run on Direct3D 11 as
// well.

#include "pr/gpu_d3d11.h"

#include "gpu/tests/kTestGpuShaders.h"
#include "tools/harness/harness_gpu.h"

#include "tools/harness/test.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11_4.h>

using namespace harness;

namespace pr_impl {

namespace {

// A device on the system's high-performance adapter, with the debug layer where it is installed. A test that finds no
// adapter with the features that the backend needs skips.
struct Fixture {
    PrGpuDevice* device = nullptr;

    Fixture() {
        PrGpuD3d11Options options = prGpuD3d11OptionsDefault();
        options.validation = true;
        // Without a pool, the device's creation is done when the constructor returns.
        device = prGpuD3d11Create(&options);
        PrStatus status = prGpuDeviceLostStatus(device);
        if (status == PrStatus_NotSupported) {
            MESSAGE("no Direct3D 11 adapter with the features that the backend needs");
            prGpuDeviceDestroy(device);
            device = nullptr;
            return;
        }
        REQUIRE(status == PrStatus_Ok);
    }

    ~Fixture() {
        prGpuDeviceDestroy(device);
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("d3d11 binds resources only to slots") {
    Fixture f;
    if (f.device == nullptr)
        return;
    PrGpuDeviceInfo info = prGpuDeviceInfo(f.device);
    CHECK(info.backend == "Direct3D 11");
    CHECK((info.features & PrGpuFeatureFlag_Bindless) == 0);
    CHECK(info.limits.resources == prGpuDeviceLimitsDefault().resources);
    CHECK(info.maxBufferSlots == 4);
    CHECK(info.maxTextureSlots == 8);
}

TEST_CASE("d3d11 refuses a pipeline whose shaders reach resources by handle, and makes one that binds slots") {
    Fixture f;
    if (f.device == nullptr)
        return;
    PrGpuShaderLibrary* library = nullptr;
    REQUIRE(prGpuShaderLibraryCreate(f.device, kTestGpuShaders, sizeof(kTestGpuShaders), &library) == PrStatus_Ok);
    PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(library);
    desc.vertex = "quadVertex";
    desc.fragment = "followed";
    desc.formats.colorCount = 1;
    desc.formats.color[0] = PrGpuFormat_Rgba8;
    PrGpuPipeline pipeline{};
    CHECK(prGpuPipelineCreateGraphics(f.device, &desc, &pipeline) == PrStatus_NotSupported);
    CHECK(pipeline.id == 0);
    desc.fragment = "slotSampled";
    REQUIRE(prGpuPipelineCreateGraphics(f.device, &desc, &pipeline) == PrStatus_Ok);
    prGpuPipelineRelease(f.device, pipeline);
    prGpuShaderLibraryDestroy(library);
}

TEST_CASE("d3d11 hands out its device, context and textures, and adopts the application's textures") {
    Fixture f;
    if (f.device == nullptr)
        return;
    PrGpuNativeDevice native = prGpuDeviceNative(f.device);
    REQUIRE(native.kind == PrGpuNativeDeviceKind_D3d11);
    ID3D11Device5* device = static_cast<ID3D11Device5*>(native.d3d11.device);
    ID3D11DeviceContext4* context = static_cast<ID3D11DeviceContext4*>(native.d3d11.context);

    // The application draws into a texture of the device's.
    PrGpuTextureUsageFlags usage = PrGpuTextureUsageFlag_RenderTarget | PrGpuTextureUsageFlag_Sampled;
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{4, 4}, usage);
    PrGpuTexture target{};
    REQUIRE(prGpuTextureCreate(f.device, &desc, &target) == PrStatus_Ok);
    PrGpuNativeTexture resource{};
    REQUIRE(prGpuTextureNative(f.device, target, PrGpuNativeTextureKind_D3d11, &resource));
    ID3D11RenderTargetView* view = nullptr;
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(static_cast<ID3D11Resource*>(resource.d3d11), nullptr, &view)));
    const float red[4] = {1, 0, 0, 1};
    context->ClearRenderTargetView(view, red);
    uint8_t read[4 * 4 * 4]{};
    PrPixels pixels{read, 16, PrUVec2{4, 4}};
    // The application leaves its target bound, which the device's work does not depend on.
    context->OMSetRenderTargets(1, &view, nullptr);
    gpuTextureRead(f.device, target, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, pixels);
    CHECK(read[0] == 255);
    CHECK(read[1] == 0);
    CHECK(read[63] == 255);
    view->Release();

    // The device draws into a texture of the application's, of which it keeps a reference of its own.
    D3D11_TEXTURE2D_DESC td{};
    td.Width = 4;
    td.Height = 4;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ID3D11Texture2D* made = nullptr;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&td, nullptr, &made)));
    PrGpuNativeTexture own{.kind = PrGpuNativeTextureKind_D3d11, .d3d11 = made};
    PrGpuTexture adopted{};
    PrGpuTextureDesc wrong = desc;
    wrong.usage |= PrGpuTextureUsageFlag_Storage;
    CHECK(prGpuTextureAdopt(f.device, &own, &wrong, nullptr, nullptr, &adopted) == PrStatus_NotSupported);
    wrong = desc;
    wrong.extent.width = 8;
    CHECK(prGpuTextureAdopt(f.device, &own, &wrong, nullptr, nullptr, &adopted) == PrStatus_NotSupported);
    bool released = false;
    REQUIRE(prGpuTextureAdopt(f.device, &own, &desc, [](void* flag) { *static_cast<bool*>(flag) = true; }, &released,
        &adopted) == PrStatus_Ok);
    made->Release();
    PrGpuCommands* commands = nullptr;
    REQUIRE(prGpuCommandsBegin(f.device, nullptr, &commands));
    PrGpuPassDesc pass{};
    pass.colorCount = 1;
    pass.color[0].texture = adopted;
    pass.color[0].load = PrGpuLoad_Clear;
    pass.color[0].store = PrGpuStore_Keep;
    pass.clearColor[0] = PrColor{0, 1, 0, 1};
    prGpuPassEnd(prGpuPassBegin(commands, &pass));
    prGpuCommandsSubmit(commands);
    gpuTextureRead(f.device, adopted, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, pixels);
    CHECK(read[0] == 0);
    CHECK(read[1] == 255);
    prGpuTextureRelease(f.device, adopted);
    prGpuTextureRelease(f.device, target);
    prGpuDeviceWaitIdle(f.device);
    CHECK(released);
    CHECK(prGpuDeviceValidationErrors(f.device) == 0);
}
