// Flat textures: a picture as one 2D texture, made once for a texture and its layer.

#include "pr/color_ycbcr.h"
#include "pr/gpu.h"
#include "pr/gpu_memory.h"
#include "pr/gpu_select.h"
#include "pr/raw_array.h"
#include "pr/texture_flat.h"

#include "tools/harness/harness_gpu.h"

#include "tools/harness/test.h"

using namespace harness;

TEST_SUITE_BEGIN("texture");

TEST_CASE("a 2D texture is its own flat texture, which a take holds a reference to") {
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    REQUIRE(device != nullptr);
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, {4, 4}, PrGpuTextureUsageFlag_Sampled);
    PrGpuTexture texture{};
    REQUIRE(prGpuTextureCreate(device, &desc, &texture) == PrStatus_Ok);
    PrTextureFlats* flats = prTextureFlatsCreate(device);
    PrTextureView view = prTextureViewWhole(device, texture, PrTextureAlpha_Premultiplied);
    PrGpuTexture flat{};
    REQUIRE(prTextureFlatsTake(flats, &view, nullptr, &flat) == PrStatus_Ok);
    CHECK(flat.id == texture.id);
    // The take's reference keeps the texture once its creator releases it.
    prGpuTextureRelease(device, texture);
    CHECK(prGpuTextureExtent(device, flat).x == 4);
    prTextureFlatsReturn(flats, flat);
    prTextureFlatsDestroy(flats);
    prGpuDeviceDestroy(device);
}

TEST_CASE("the takes of a layer of an array texture share one view of the layer, which the last return frees") {
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    REQUIRE(device != nullptr);
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_R8, {2, 1}, PrGpuTextureUsageFlag_Sampled);
    desc.kind = PrGpuTextureKind_2dArray;
    desc.extent.depth = 3;
    PrGpuTexture array{};
    REQUIRE(prGpuTextureCreate(device, &desc, &array) == PrStatus_Ok);
    for (uint16_t layer = 0; layer < 3; ++layer) {
        const uint8_t texels[2] = {uint8_t(10 * layer), uint8_t(10 * layer + 1)};
        PrGpuTextureRegion region = prGpuTextureRegion2d({0, 0}, {2, 1});
        region.firstLayer = layer;
        prGpuTextureUpload(device, array, &region, texels, 2, 0);
    }
    PrTextureFlats* flats = prTextureFlatsCreate(device);
    PrTextureView view = prTextureViewWhole(device, array, PrTextureAlpha_Premultiplied);
    view.layer = 2;
    PrGpuTexture first{};
    PrGpuTexture second{};
    PrGpuTexture other{};
    REQUIRE(prTextureFlatsTake(flats, &view, nullptr, &first) == PrStatus_Ok);
    REQUIRE(prTextureFlatsTake(flats, &view, nullptr, &second) == PrStatus_Ok);
    view.layer = 1;
    REQUIRE(prTextureFlatsTake(flats, &view, nullptr, &other) == PrStatus_Ok);
    CHECK(first.id != 0);
    CHECK(first.id != array.id);
    CHECK(second.id == first.id);
    CHECK(other.id != first.id);
    CHECK(prGpuTextureDesc(device, first).kind == PrGpuTextureKind_2d);
    uint8_t read[2]{};
    gpuTextureRead(device, first, PrGpuAccessFlag_ShaderRead, {0, 0}, PrPixels{read, 2, {2, 1}});
    CHECK(read[0] == 20);
    CHECK(read[1] == 21);
    gpuTextureRead(device, other, PrGpuAccessFlag_ShaderRead, {0, 0}, PrPixels{read, 2, {2, 1}});
    CHECK(read[0] == 10);
    // The set keeps the array texture while it keeps a view of it.
    prGpuTextureRelease(device, array);
    prTextureFlatsReturn(flats, first);
    gpuTextureRead(device, second, PrGpuAccessFlag_ShaderRead, {0, 0}, PrPixels{read, 2, {2, 1}});
    CHECK(read[0] == 20);
    // The last return frees the view.
    prTextureFlatsReturn(flats, second);
    prTextureFlatsReturn(flats, other);
    prTextureFlatsDestroy(flats);
    prGpuDeviceDestroy(device);
}

TEST_CASE("the takes of a picture of Y'CbCr share its resolve into RGB" * doctest::skip(!gpuTests())) {
    PrGpuDevice* device = nullptr;
    if (gpuDeviceCreate(PrGpuBackend_Default, nullptr, &device) != PrStatus_Ok)
        return;
    const PrGpuFormat format = PrGpuFormat_Gbr8Biplanar420;
    if (!prGpuDeviceSupportsFormat(device, format, PrGpuTextureUsageFlag_Sampled)) {
        prGpuDeviceDestroy(device);
        return;
    }
    PrTextureView picture{.format = format, .extent = {2, 2}, .levelCount = 1};
    picture.ycbcr = PrColorYcbcr{
        .bitDepth = 8,
        .siting = PrColorChromaSiting_Center,
        .subsamplingX = 1,
        .subsamplingY = 1,
    };
    REQUIRE(prColorYcbcrFromCicp(1, 1, true, &picture.ycbcr));
    PrGpuTextureDesc desc = prGpuTextureDesc2d(format, {2, 2}, PrGpuTextureUsageFlag_Sampled);
    REQUIRE(prGpuTextureCreate(device, &desc, &picture.texture) == PrStatus_Ok);
    // Full-range mid gray: luma 128, and neutral chroma.
    const uint8_t luma[4] = {128, 128, 128, 128};
    const uint8_t chroma[2] = {128, 128};
    PrGpuTextureRegion region = prGpuTextureRegion2d({0, 0}, {2, 2});
    prGpuTextureUpload(device, picture.texture, &region, luma, 2, 0);
    region = prGpuTextureRegion2d({0, 0}, {1, 1});
    region.plane = 1;
    prGpuTextureUpload(device, picture.texture, &region, chroma, 2, 0);
    PrTextureFlats* flats = prTextureFlatsCreate(device);
    PrGpuTexture first{};
    PrGpuTexture second{};
    // A device that runs no shaders, as a memory device, resolves nothing.
    PrStatus status = prTextureFlatsTake(flats, &picture, nullptr, &first);
    if (status == PrStatus_NotSupported) {
        prTextureFlatsDestroy(flats);
        prGpuTextureRelease(device, picture.texture);
        prGpuDeviceDestroy(device);
        return;
    }
    REQUIRE(status == PrStatus_Ok);
    REQUIRE(prTextureFlatsTake(flats, &picture, nullptr, &second) == PrStatus_Ok);
    CHECK(first.id != 0);
    CHECK(second.id == first.id);
    CHECK(prGpuTextureDesc(device, first).format == PrGpuFormat_Rgba8);
    uint8_t texels[2][8]{};
    gpuTextureRead(device, first, PrGpuAccessFlag_ShaderRead, {0, 0}, PrPixels{&texels[0][0], 8, {2, 2}});
    for (uint32_t c = 0; c < 3; ++c)
        CHECK(texels[1][4 + c] == doctest::Approx(128).epsilon(0.02));
    CHECK(texels[1][7] == 255);
    prTextureFlatsReturn(flats, first);
    prTextureFlatsReturn(flats, second);
    prTextureFlatsDestroy(flats);
    prGpuTextureRelease(device, picture.texture);
    prGpuDeviceDestroy(device);
}

TEST_CASE("a copy premultiplies a picture of straight alpha, holds a region alone, and is keyed by its changes" *
        doctest::skip(!gpuTests())) {
    PrGpuDevice* device = nullptr;
    if (gpuDeviceCreate(PrGpuBackend_Default, nullptr, &device) != PrStatus_Ok)
        return;
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, {4, 1}, PrGpuTextureUsageFlag_Sampled);
    PrGpuTexture texture{};
    REQUIRE(prGpuTextureCreate(device, &desc, &texture) == PrStatus_Ok);
    const uint8_t texels[16] = {10, 20, 30, 255, 255, 0, 0, 128, 0, 255, 0, 64, 1, 2, 3, 255};
    PrGpuTextureRegion region = prGpuTextureRegion2d({0, 0}, {4, 1});
    prGpuTextureUpload(device, texture, &region, texels, 16, 0);
    PrTextureFlats* flats = prTextureFlatsCreate(device);
    PrTextureView view = prTextureViewWhole(device, texture, PrTextureAlpha_Straight);
    view.changes = 7;
    PrGpuTexture whole{};
    PrStatus status = prTextureFlatsTake(flats, &view, nullptr, &whole);
    if (status == PrStatus_NotSupported) {
        prTextureFlatsDestroy(flats);
        prGpuTextureRelease(device, texture);
        prGpuDeviceDestroy(device);
        return;
    }
    REQUIRE(status == PrStatus_Ok);
    CHECK(whole.id != texture.id);
    PrTextureFlatAsk ask{.region = PrRect{1, 0, 3, 1}, .extent = {2, 1}};
    PrGpuTexture part{};
    PrGpuTexture again{};
    REQUIRE(prTextureFlatsTake(flats, &view, &ask, &part) == PrStatus_Ok);
    REQUIRE(prTextureFlatsTake(flats, &view, &ask, &again) == PrStatus_Ok);
    CHECK(again.id == part.id);
    // A view of other texels, as after the texture changed, is copied again.
    view.changes = 8;
    PrGpuTexture changed{};
    REQUIRE(prTextureFlatsTake(flats, &view, &ask, &changed) == PrStatus_Ok);
    CHECK(changed.id != part.id);
    uint8_t read[16]{};
    gpuTextureRead(device, whole, PrGpuAccessFlag_ShaderRead, {0, 0}, PrPixels{read, 16, {4, 1}});
    CHECK(read[0] == 10);
    CHECK(read[4] == 128);
    CHECK(read[7] == 128);
    CHECK(read[9] == 64);
    uint8_t held[8]{};
    gpuTextureRead(device, part, PrGpuAccessFlag_ShaderRead, {0, 0}, PrPixels{held, 8, {2, 1}});
    CHECK(prGpuTextureExtent(device, part).x == 2);
    CHECK(held[0] == 128);
    CHECK(held[3] == 128);
    CHECK(held[5] == 64);
    CHECK(held[7] == 64);
    const PrGpuTexture taken[] = {whole, part, again, changed};
    for (PrGpuTexture flat : taken)
        prTextureFlatsReturn(flats, flat);
    prTextureFlatsDestroy(flats);
    prGpuTextureRelease(device, texture);
    prGpuDeviceDestroy(device);
}

TEST_CASE("a copy in parts holds each part apart, padded by its edge texels" * doctest::skip(!gpuTests())) {
    PrGpuDevice* device = nullptr;
    if (gpuDeviceCreate(PrGpuBackend_Default, nullptr, &device) != PrStatus_Ok)
        return;
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, {6, 1}, PrGpuTextureUsageFlag_Sampled);
    PrGpuTexture texture{};
    REQUIRE(prGpuTextureCreate(device, &desc, &texture) == PrStatus_Ok);
    // Three parts of two texels each: red, green and blue.
    uint8_t texels[24]{};
    for (uint32_t i = 0; i < 6; ++i) {
        texels[i * 4 + i / 2] = 255;
        texels[i * 4 + 3] = 255;
    }
    PrGpuTextureRegion region = prGpuTextureRegion2d({0, 0}, {6, 1});
    prGpuTextureUpload(device, texture, &region, texels, 24, 0);
    PrTextureFlats* flats = prTextureFlatsCreate(device);
    PrTextureView view = prTextureViewWhole(device, texture, PrTextureAlpha_Premultiplied);
    PrTextureFlatAsk ask{.region = PrRect{0, 0, 6, 1}, .levels = true, .parts = true, .cutsX = {2, 4}, .cutsY = {0, 1}};
    float shiftX[3];
    float shiftY[3];
    PrUVec2 extent{};
    prTextureFlatPlaceParts(&ask, shiftX, shiftY, &extent);
    constexpr uint32_t kGutter = kPrTextureFlatPartGutter;
    // Each part lies a gutter past the last's, at a multiple of every level's texel but the last's.
    CHECK(shiftX[0] == float(kGutter));
    CHECK(shiftX[1] - shiftX[0] - 2 >= float(2 * kGutter));
    CHECK(shiftX[2] - shiftX[1] - 2 >= float(2 * kGutter));
    CHECK(uint32_t(shiftX[1] + 2) % (kGutter / 2) == 0);
    CHECK(extent.x == uint32_t(shiftX[2]) + 6 + kGutter);
    PrGpuTexture copy{};
    PrStatus status = prTextureFlatsTake(flats, &view, &ask, &copy);
    if (status == PrStatus_NotSupported) {
        prTextureFlatsDestroy(flats);
        prGpuTextureRelease(device, texture);
        prGpuDeviceDestroy(device);
        return;
    }
    REQUIRE(status == PrStatus_Ok);
    CHECK(prGpuTextureExtent(device, copy).x == extent.x);
    CHECK(prGpuTextureDesc(device, copy).levels == kPrTextureFlatPartLevels);
    RawArray<uint8_t> row;
    row.resize(extent.x * 4);
    int32_t y = int32_t(shiftY[1]);
    gpuTextureRead(device, copy, PrGpuAccessFlag_ShaderRead, {0, y}, PrPixels{row.data, extent.x * 4, {extent.x, 1}});
    auto channel = [&](float x) { return row.data[uint32_t(x) * 4] != 0 ? 0 : row.data[uint32_t(x) * 4 + 1] != 0 ? 1 : 2; };
    for (uint32_t part = 0; part < 3; ++part) {
        CAPTURE(part);
        float first = shiftX[part] + float(2 * part);
        CHECK(channel(first) == int(part));
        CHECK(channel(first + 1) == int(part));
        // The gutters repeat the part's edge texels.
        CHECK(channel(first - float(kGutter)) == int(part));
        CHECK(channel(first + 1 + float(kGutter)) == int(part));
        CHECK(row.data[uint32_t(first + 1 + float(kGutter)) * 4 + 3] == 255);
    }
    row.reset();
    prTextureFlatsReturn(flats, copy);
    prTextureFlatsDestroy(flats);
    prGpuTextureRelease(device, texture);
    prGpuDeviceDestroy(device);
}

TEST_SUITE_END();
