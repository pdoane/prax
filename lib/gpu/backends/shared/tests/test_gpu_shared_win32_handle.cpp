// The devices' adoption of Direct3D 11 textures that a Win32 handle shares, of RGBA and of biplanar Y'CbCr.

#include "pr/array.h"
#include "pr/mem.h"

#include "gpu/tests/gpu_fixture.h"
#include "tools/harness/harness_gpu.h"

#include "tools/harness/test.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11_1.h>
#include <dxgi1_4.h>

namespace pr_impl {

using namespace harness;

namespace {

// A Direct3D 11 texture on the adapter of a device, which an NT handle shares.
struct SharedTexture {
    ID3D11Device* device;
    ID3D11Texture2D* texture;
    HANDLE handle;
};

// Makes a texture of `format` and `extent` on the adapter of `luid` whose texels are `texels`, rows `stride` bytes
// apart, and shares it. The chroma of NV12 follows its luma's rows.
SharedTexture sharedTextureMake(uint64_t luid, DXGI_FORMAT format, PrUVec2 extent, const void* texels, UINT stride) {
    SharedTexture shared{};
    IDXGIFactory4* factory = nullptr;
    REQUIRE(SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))));
    LUID adapterLuid{.LowPart = DWORD(luid), .HighPart = LONG(luid >> 32)};
    IDXGIAdapter* adapter = nullptr;
    REQUIRE(SUCCEEDED(factory->EnumAdapterByLuid(adapterLuid, IID_PPV_ARGS(&adapter))));
    factory->Release();
    REQUIRE(SUCCEEDED(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
        &shared.device, nullptr, nullptr)));
    adapter->Release();
    D3D11_TEXTURE2D_DESC desc{
        .Width = extent.x,
        .Height = extent.y,
        .MipLevels = 1,
        .ArraySize = 1,
        .Format = format,
        .SampleDesc = {1, 0},
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_SHADER_RESOURCE,
        .MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE,
    };
    D3D11_SUBRESOURCE_DATA data{.pSysMem = texels, .SysMemPitch = stride};
    REQUIRE(SUCCEEDED(shared.device->CreateTexture2D(&desc, &data, &shared.texture)));
    IDXGIResource1* resource = nullptr;
    REQUIRE(SUCCEEDED(shared.texture->QueryInterface(IID_PPV_ARGS(&resource))));
    REQUIRE(SUCCEEDED(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ, nullptr, &shared.handle)));
    resource->Release();
    // The texels are written before another device reads them.
    ID3D11DeviceContext* context = nullptr;
    shared.device->GetImmediateContext(&context);
    context->Flush();
    context->Release();
    return shared;
}

void sharedTextureDestroy(SharedTexture& shared) {
    CloseHandle(shared.handle);
    shared.texture->Release();
    shared.device->Release();
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a device adopts a Direct3D texture of NV12 that a handle shares, and reads each plane through a view of it") {
    onEachBackend([](Fixture& f) {
        if (!prGpuDeviceAdoptsTexture(f.device, PrGpuNativeTextureKind_Win32Handle))
            return;
        CAPTURE(prGpuDeviceInfo(f.device).backend);
        // A 64 by 64 picture whose luma is x + 2 y, and whose 32 by 32 chroma samples are x + y and 255 - x - y.
        constexpr uint32_t kSize = 64;
        Array<uint8_t> texels(kSize * kSize * 3 / 2);
        for (uint32_t y = 0; y < kSize; ++y) {
            for (uint32_t x = 0; x < kSize; ++x)
                texels[y * kSize + x] = uint8_t(x + 2 * y);
        }
        for (uint32_t y = 0; y < kSize / 2; ++y) {
            for (uint32_t x = 0; x < kSize / 2; ++x) {
                texels[kSize * kSize + y * kSize + 2 * x] = uint8_t(x + y);
                texels[kSize * kSize + y * kSize + 2 * x + 1] = uint8_t(255 - x - y);
            }
        }
        SharedTexture shared = sharedTextureMake(prGpuDeviceInfo(f.device).adapterLuid, DXGI_FORMAT_NV12,
            {kSize, kSize}, texels.data(), kSize);
        PrGpuNativeTexture native{.kind = PrGpuNativeTextureKind_Win32Handle, .win32Handle = shared.handle};
        PrGpuTextureDesc desc =
            prGpuTextureDesc2d(PrGpuFormat_Gbr8Biplanar420, {kSize, kSize}, PrGpuTextureUsageFlag_Sampled);
        // A Vulkan device whose driver misplaces the planes of what it imports refuses the texture.
        bool released = false;
        PrGpuTexture texture{};
        PrStatus status = prGpuTextureAdopt(f.device, &native, &desc,
            [](void* context) { *static_cast<bool*>(context) = true; }, &released, &texture);
        bool vulkan = f.backend == PrGpuBackend_Vulkan;
        REQUIRE((status == PrStatus_Ok || (vulkan && status == PrStatus_NotSupported)));
        if (status != PrStatus_Ok) {
            sharedTextureDestroy(shared);
            return;
        }

        Array<uint8_t> luma(kSize * kSize);
        gpuTextureRead(f.device, prGpuTexturePlane(f.device, texture, 0), PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0},
            PrPixels{luma.data(), kSize, {kSize, kSize}});
        CHECK(prMemEquals(luma.data(), texels.data(), luma.count()));
        Array<uint8_t> chroma(kSize * kSize / 2);
        gpuTextureRead(f.device, prGpuTexturePlane(f.device, texture, 1), PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0},
            PrPixels{chroma.data(), kSize, {kSize / 2, kSize / 2}});
        CHECK(prMemEquals(chroma.data(), texels.data() + kSize * kSize, chroma.count()));
        CHECK_FALSE(prGpuDeviceIsLost(f.device));

        // The device releases the texture once its work is done, and the caller then closes the handle.
        CHECK_FALSE(released);
        prGpuTextureRelease(f.device, texture);
        prGpuDeviceWaitIdle(f.device);
        CHECK(released);
        sharedTextureDestroy(shared);
    });
}

TEST_CASE("a device adopts a Direct3D texture of RGBA that a handle shares") {
    onEachBackend([](Fixture& f) {
        if (!prGpuDeviceAdoptsTexture(f.device, PrGpuNativeTextureKind_Win32Handle))
            return;
        CAPTURE(prGpuDeviceInfo(f.device).backend);
        constexpr uint32_t kSize = 16;
        Array<uint8_t> texels(kSize * kSize * 4);
        for (uint32_t i = 0; i < texels.count(); ++i)
            texels[i] = uint8_t(i * 7);
        SharedTexture shared = sharedTextureMake(prGpuDeviceInfo(f.device).adapterLuid, DXGI_FORMAT_R8G8B8A8_UNORM,
            {kSize, kSize}, texels.data(), kSize * 4);
        PrGpuNativeTexture native{.kind = PrGpuNativeTextureKind_Win32Handle, .win32Handle = shared.handle};
        PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, {kSize, kSize}, PrGpuTextureUsageFlag_Sampled);
        PrGpuTexture texture{};
        REQUIRE(prGpuTextureAdopt(f.device, &native, &desc, nullptr, nullptr, &texture) == PrStatus_Ok);
        Array<uint8_t> read(texels.count());
        gpuTextureRead(f.device, texture, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0},
            PrPixels{read.data(), kSize * 4, {kSize, kSize}});
        CHECK(prMemEquals(read.data(), texels.data(), read.count()));
        prGpuTextureRelease(f.device, texture);
        prGpuDeviceWaitIdle(f.device);
        sharedTextureDestroy(shared);
    });
}
