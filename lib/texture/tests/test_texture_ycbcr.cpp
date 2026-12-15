// The resolve of pictures in planes of Y'CbCr into RGB textures.

#include "pr/array.h"
#include "pr/color_ycbcr.h"
#include "pr/float.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/mem.h"
#include "pr/texture_cache.h"
#include "pr/texture_ycbcr.h"

#include "tools/harness/harness_gpu.h"
#include "tools/harness/texture_await.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// A device of a backend that renders, or null if the machine has none of that backend.
PrGpuDevice* PR_NULLABLE renderingDevice(PrGpuBackend backend) {
    PrGpuDevice* device = nullptr;
    if (gpuDeviceCreate(backend, nullptr, &device) != PrStatus_Ok)
        return nullptr;
    return device;
}

// Uploads `texels`, rows `rowBytes` apart, into plane `plane` of a planar texture, whose extent is `extent`.
void uploadPlane(PrGpuDevice* device, PrGpuTexture texture, uint8_t plane, PrUVec2 extent, const uint8_t* texels,
        uint32_t rowBytes) {
    PrGpuTextureRegion region = prGpuTextureRegion2d({0, 0}, extent);
    region.plane = plane;
    prGpuTextureUpload(device, texture, &region, texels, rowBytes, 0);
}

// Returns the R'G'B' of 8-bit luma and chroma by the picture's map, as 8-bit values.
PrVec3 expected(const float matrix[12], float luma, float cb, float cr) {
    float out[3];
    for (uint32_t row = 0; row < 3; ++row) {
        float v = matrix[row * 4] * luma + matrix[row * 4 + 1] * cb + matrix[row * 4 + 2] * cr + matrix[row * 4 + 3];
        out[row] = prF32Clamp(v, 0, 1) * 255;
    }
    return PrVec3{out[0], out[1], out[2]};
}

bool near(const uint8_t* texel, PrVec3 rgb) {
    return prF32Abs(float(texel[0]) - rgb.x) <= 1.5f && prF32Abs(float(texel[1]) - rgb.y) <= 1.5f &&
        prF32Abs(float(texel[2]) - rgb.z) <= 1.5f && texel[3] == 255;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("texture");

TEST_CASE("a picture in planes of Y'CbCr resolves into RGB, with chroma filtered where its siting puts it" *
        doctest::skip(!gpuTests())) {
    const PrGpuBackend backends[] =
        {PrGpuBackend_Metal, PrGpuBackend_Metal4, PrGpuBackend_Vulkan, PrGpuBackend_D3d12, PrGpuBackend_Webgpu};
    PrGpuBackend backend = PrGpuBackend_Count;
    SUBCASE("Metal") { backend = backends[0]; }
    SUBCASE("Metal 4") { backend = backends[1]; }
    SUBCASE("Vulkan") { backend = backends[2]; }
    SUBCASE("Direct3D 12") { backend = backends[3]; }
    SUBCASE("WebGPU") { backend = backends[4]; }
    PrGpuDevice* device = renderingDevice(backend);
    if (device == nullptr)
        return;

    // 4 by 2 luma, and 2 by 1 chroma, centered: luma column 1 lies three quarters of the way to the first chroma
    // sample's center from the second's, so it reads three quarters of the first and a quarter of the second.
    const uint8_t luma[2][4] = {{16, 80, 160, 235}, {235, 160, 80, 16}};
    const uint8_t chroma[2][2] = {{128, 128}, {200, 60}};
    const uint8_t cb[2] = {128, 200};
    const uint8_t cr[2] = {128, 60};
    const PrGpuFormat formats[] = {PrGpuFormat_Gbr8Biplanar420, PrGpuFormat_Gbr8Triplanar420};
    for (PrGpuFormat format : formats) {
        CAPTURE(int(format));
        if (!prGpuDeviceSupportsFormat(device, format, PrGpuTextureUsageFlag_Sampled))
            continue;
        PrTextureView picture{.format = format};
        picture.ycbcr = PrColorYcbcr{
            .bitDepth = 8,
            .siting = PrColorChromaSiting_Center,
            .subsamplingX = 1,
            .subsamplingY = 1,
        };
        REQUIRE(prColorYcbcrFromCicp(1, 1, false, &picture.ycbcr));
        PrGpuTextureDesc desc = prGpuTextureDesc2d(format, {4, 2}, PrGpuTextureUsageFlag_Sampled);
        REQUIRE(prGpuTextureCreate(device, &desc, &picture.texture) == PrStatus_Ok);
        uploadPlane(device, picture.texture, 0, {4, 2}, &luma[0][0], 4);
        if (format == PrGpuFormat_Gbr8Biplanar420) {
            uploadPlane(device, picture.texture, 1, {2, 1}, &chroma[0][0], 4);
        } else {
            uploadPlane(device, picture.texture, 1, {2, 1}, cb, 2);
            uploadPlane(device, picture.texture, 2, {2, 1}, cr, 2);
        }
        PrGpuTextureDesc targetDesc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, {4, 2},
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        PrGpuTexture target{};
        REQUIRE(prGpuTextureCreate(device, &targetDesc, &target) == PrStatus_Ok);
        PrTextureYcbcrResolver* resolver = prTextureYcbcrResolverCreate(device);
        REQUIRE(prTextureYcbcrResolve(resolver, &picture, target) == PrStatus_Ok);
        uint8_t texels[2][16]{};
        gpuTextureRead(device, target, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, PrPixels{&texels[0][0], 16, {4, 2}});

        float matrix[12];
        prTextureYcbcrMatrix(&picture.ycbcr, matrix);
        auto at = [](uint8_t code) { return float(code) / 255; };
        // Column 1 mixes the chroma samples 3 to 1, and column 2 1 to 3. Columns 0 and 3 clamp to the nearest.
        const float weights[4] = {1, 0.75f, 0.25f, 0};
        for (uint32_t y = 0; y < 2; ++y) {
            for (uint32_t x = 0; x < 4; ++x) {
                CAPTURE(x);
                CAPTURE(y);
                float w = weights[x];
                float b = at(cb[0]) * w + at(cb[1]) * (1 - w);
                float r = at(cr[0]) * w + at(cr[1]) * (1 - w);
                CHECK(near(&texels[y][x * 4], expected(matrix, at(luma[y][x]), b, r)));
            }
        }
        prTextureYcbcrResolverDestroy(resolver);
        prGpuTextureRelease(device, target);
        prGpuTextureRelease(device, picture.texture);
    }
    prGpuDeviceDestroy(device);
}

TEST_CASE("a cache realizes a source of Y'CbCr as the planar texture that it provides, with its Y'CbCr" *
        doctest::skip(!gpuTests())) {
    const PrGpuBackend backends[] =
        {PrGpuBackend_Metal, PrGpuBackend_Metal4, PrGpuBackend_Vulkan, PrGpuBackend_D3d12, PrGpuBackend_Webgpu};
    PrGpuBackend backend = PrGpuBackend_Count;
    SUBCASE("Metal") { backend = backends[0]; }
    SUBCASE("Metal 4") { backend = backends[1]; }
    SUBCASE("Vulkan") { backend = backends[2]; }
    SUBCASE("Direct3D 12") { backend = backends[3]; }
    SUBCASE("WebGPU") { backend = backends[4]; }
    PrGpuDevice* device = renderingDevice(backend);
    if (device == nullptr)
        return;
    if (!prGpuDeviceSupportsFormat(device, PrGpuFormat_Gbr8Biplanar420, PrGpuTextureUsageFlag_Sampled)) {
        prGpuDeviceDestroy(device);
        return;
    }
    PrTextureDesc desc = prTextureDesc2d(PrGpuFormat_Gbr8Biplanar420, {8, 4}, PrTextureAlpha_None);
    desc.ycbcr = PrColorYcbcr{.bitDepth = 8, .siting = PrColorChromaSiting_Left, .subsamplingX = 1, .subsamplingY = 1};
    REQUIRE(prColorYcbcrFromCicp(1, 1, false, &desc.ycbcr));
    PrGpuTexture made{};
    PrTextureSourceDesc sourceDesc{
        .texture = desc,
        .flags = PrTextureSourceFlag_ProvidesTextures,
        .read = [](void* PR_NULLABLE context, PrTextureRead* read) {
            PrGpuTexture* out = static_cast<PrGpuTexture*>(context);
            PrGpuDevice* on = prTextureReadInfo(read)->device;
            PrGpuTextureDesc gpu =
                prGpuTextureDesc2d(PrGpuFormat_Gbr8Biplanar420, {8, 4}, PrGpuTextureUsageFlag_Sampled);
            REQUIRE(prGpuTextureCreate(on, &gpu, out) == PrStatus_Ok);
            prTextureReadCompleteTexture(read, *out);
        },
        .context = &made,
    };
    const PrTextureSource* source = prTextureSourceCreate(&sourceDesc);
    PrTextureCacheDesc cacheDesc = prTextureCacheDescDefault(device);
    PrTextureCache* cache = prTextureCacheCreate(&cacheDesc);
    PrTextureView region{};
    REQUIRE(textureCacheView(cache, source, prTextureCacheAskEncoded(PrTextureCacheFlag_Levels), &region) ==
        PrTextureCacheState_Ready);
    CHECK(region.texture.id == made.id);
    CHECK(prMemEquals(&region.ycbcr, &desc.ycbcr, sizeof(PrColorYcbcr)));
    CHECK(region.levelCount == 1);
    // Y'CbCr is read as encoded color, and not as data.
    PrTextureCacheAsk data = prTextureCacheAskEncoded(0);
    data.values = PrTextureValues_Data;
    CHECK(textureCacheView(cache, source, data, &region) == PrTextureCacheState_Failed);
    prTextureSourceRelease(source);
    prTextureCacheDestroy(cache);
    prGpuDeviceDestroy(device);
}

TEST_SUITE_END();
