// Textures and environments set from sources: the renderer asks its texture cache for a texture's source and draws the
// stand-in until the texels arrive, and reads an environment's source while the environment keeps its light.

#include "pr/array.h"
#include "pr/gpu.h"
#include "pr/mem.h"
#include "pr/render.h"
#include "pr/render_environment.h"
#include "pr/render_resource.h"
#include "pr/render_scene.h"
#include "pr/texture.h"
#include "pr/texture_cache.h"

#include "tools/harness/harness_gpu.h"
#include "tools/harness/render_fixture.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// A source of one level of texels whose reads wait until the test completes them, or complete at once.
struct LateTexels {
    PrTextureDesc desc{};
    Array<uint8_t> texels;
    bool deferred = true;
    uint32_t reads = 0;
    Array<PrTextureRead*> waiting;

    static void read(void* PR_NULLABLE context, PrTextureRead* read) {
        LateTexels* late = static_cast<LateTexels*>(context);
        ++late->reads;
        if (late->deferred)
            late->waiting.push(read);
        else
            late->complete(read);
    }

    void complete(PrTextureRead* read) {
        const PrTextureReadDesc& info = *prTextureReadInfo(read);
        for (uint32_t layer = 0; layer < info.layerCount; ++layer) {
            size_t size = prTextureLevelSize(&desc, 0);
            prMemCopy(prTextureReadStorage(read) + prTextureReadOffset(&desc, &info, 0, info.firstLayer + layer),
                texels.begin() + size * (info.firstLayer + layer), size);
        }
        prTextureReadComplete(read, PrStatus_Ok);
    }

    // Completes the reads that wait, and returns their number.
    uint32_t completeWaiting() {
        Array<PrTextureRead*> pending = waiting;
        waiting.clear();
        for (PrTextureRead* read : pending)
            complete(read);
        return pending.count();
    }

    // Returns a source of `desc`, whose texels are `bytes`, every layer's first level after another.
    const PrTextureSource* source(const PrTextureDesc& made, PrByteView bytes) {
        desc = made;
        texels.clear();
        texels.append(bytes);
        PrTextureSourceDesc source{.texture = desc, .read = read, .context = this};
        return prTextureSourceCreate(&source);
    }
};

// Returns an opaque 2D texture of `extent` texels of 8 bits, each `texel`.
PrTextureDesc opaque(PrUVec2 extent) {
    return prTextureDesc2d(PrGpuFormat_Rgba8, extent, PrTextureAlpha_None);
}

// Returns the bytes of `count` texels of four bytes, each `texel`.
Array<uint8_t> repeated(uint32_t count, const uint8_t texel[4]) {
    Array<uint8_t> bytes;
    for (uint32_t i = 0; i < count; ++i)
        bytes.append(PrByteView{texel, 4});
    return bytes;
}

// The values that a base color is read as.
constexpr PrRenderTextureValues kColor{.color = true, .channels = PrRenderChannelFlag_Rgba};

// A quad that fills the front view with an unlit material whose color is its texture.
struct Card {
    PrRenderScene scene;
    PrRenderMaterial material;
};

Card createCard(Fixture& f, PrRenderTexture texture) {
    Card card{};
    card.scene = prRenderSceneCreate(f.render);
    PrRenderUnlitMaterial unlit = prRenderUnlitMaterialDefault();
    unlit.colorTexture = useOf(f, texture);
    unlit.colorTexture.sampler = prGpuSamplerDescDefault(PrGpuFilter_Nearest, PrGpuAddress_Repeat);
    card.material = createMaterial(f, unlit);
    PrRenderUpdate* update = prRenderUpdateBegin(f.render, card.scene);
    addInstance(update, createQuad(f), card.material, placed({0, 0, 0}, {2, 2, 1}));
    prRenderUpdateCommit(update);
    return card;
}

// Returns the middle texel of the card's front view.
PrVec3 middleOf(Fixture& f, const Card& card) {
    Image image = f.view(frontView(card.scene));
    const float* texel = image.at(kExtent.x / 2, kExtent.y / 2);
    return PrVec3{texel[0], texel[1], texel[2]};
}

void checkNear(PrVec3 seen, PrVec3 expected, float tolerance) {
    CAPTURE(seen.x);
    CAPTURE(seen.y);
    CAPTURE(seen.z);
    CHECK(prF32Abs(seen.x - expected.x) <= tolerance);
    CHECK(prF32Abs(seen.y - expected.y) <= tolerance);
    CHECK(prF32Abs(seen.z - expected.z) <= tolerance);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("render source" * doctest::skip(!gpuTests()));

TEST_CASE("a texture set from a source draws its stand-in, and its texels once they arrive") {
    onEachDevice([](Fixture& f) {
        LateTexels late;
        const uint8_t red[4] = {255, 0, 0, 255};
        Array<uint8_t> bytes = repeated(4 * 4, red);
        const PrTextureSource* source = late.source(opaque({4, 4}), PrByteView{bytes.begin(), bytes.count()});
        PrRenderTexture texture = prRenderTextureCreate(f.render);
        prRenderTextureSetSource(f.render, texture, source, &kColor);
        prTextureSourceRelease(source);
        Card card = createCard(f, texture);
        // The read waits, so the texture is pending and the frame draws the unlit type's white stand-in.
        CHECK(prRenderTextureLoad(f.render, texture).load == PrRenderLoad_Pending);
        checkNear(middleOf(f, card), {1, 1, 1}, 1e-3f);
        CHECK_FALSE(prRenderTextureIsReady(f.render, texture));
        // The read completes, the cache uploads the texels, and the next frame samples them.
        CHECK(late.completeWaiting() == 1);
        PrRenderLoadInfo load = prRenderTextureLoad(f.render, texture);
        CHECK(load.load == PrRenderLoad_Ready);
        // Rgba8Srgb with every level down to one texel.
        CHECK(load.bytes == (16 + 4 + 1) * 4);
        checkNear(middleOf(f, card), {1, 0, 0}, 1e-3f);
        CHECK(prRenderTextureIsReady(f.render, texture));
        prRenderTextureDestroy(f.render, texture);
        prRenderMaterialDestroy(f.render, card.material);
        prRenderSceneDestroy(f.render, card.scene);
    });
}

TEST_CASE("an image that materials and a drawing read is one texture for its data and one for its color") {
    onEachDevice([](Fixture& f) {
        LateTexels late;
        late.deferred = false;
        const uint8_t gray[4] = {100, 150, 200, 255};
        Array<uint8_t> bytes = repeated(8 * 8, gray);
        const PrTextureSource* source = late.source(opaque({8, 8}), PrByteView{bytes.begin(), bytes.count()});
        PrTextureCacheInfo before = prTextureCacheInfo(f.textureCache);
        // Two materials' textures of the same image, read as data of two channels and of three.
        PrRenderTexture first = prRenderTextureCreate(f.render);
        PrRenderTexture second = prRenderTextureCreate(f.render);
        PrRenderTextureValues roughness{.color = false, .channels = PrRenderChannelFlag_G | PrRenderChannelFlag_B};
        PrRenderTextureValues normal{.color = false, .channels = PrRenderChannelFlag_Rgb};
        prRenderTextureSetSource(f.render, first, source, &roughness);
        prRenderTextureSetSource(f.render, second, source, &normal);
        CHECK(prRenderTextureWait(f.render, first).load == PrRenderLoad_Ready);
        CHECK(prRenderTextureWait(f.render, second).load == PrRenderLoad_Ready);
        PrTextureCacheInfo data = prTextureCacheInfo(f.textureCache);
        CHECK(data.textures == before.textures + 1);
        CHECK(late.reads == 1);
        // A material that reads the image as color, and a drawing of lib/draw that reads its encoded values in one
        // level, premultiplied, share a texture of the Srgb form: the drawing's region names it through its plain form.
        PrRenderTexture color = prRenderTextureCreate(f.render);
        prRenderTextureSetSource(f.render, color, source, &kColor);
        CHECK(prRenderTextureWait(f.render, color).load == PrRenderLoad_Ready);
        PrTextureRegion drawn{};
        CHECK(prTextureCacheRealize(f.textureCache, source, prTextureCacheAskEncoded(0), &drawn) ==
            PrTextureCacheState_Ready);
        PrTextureCacheInfo after = prTextureCacheInfo(f.textureCache);
        CHECK(after.textures == data.textures + 1);
        CHECK(after.slots == before.slots);
        CHECK(late.reads == 2);
        PrGpuTextureDesc plain = prGpuTextureDesc(f.device, drawn.texture.texture);
        CHECK(plain.format == PrGpuFormat_Rgba8);
        CHECK(plain.levels == prGpuMipLevels(PrUVec2{8, 8}));
        // The material reads the texels decoded to linear light, and the drawing's view reads them as stored.
        Card card = createCard(f, color);
        PrVec3 linear{0.12744f, 0.30499f, 0.57758f};
        checkNear(middleOf(f, card), linear, 2e-3f);
        prRenderMaterialDestroy(f.render, card.material);
        prRenderSceneDestroy(f.render, card.scene);
        prTextureSourceRelease(source);
        prRenderTextureDestroy(f.render, first);
        prRenderTextureDestroy(f.render, second);
        prRenderTextureDestroy(f.render, color);
    });
}

TEST_CASE("an environment set from a source keeps the light that it had until the source has been read") {
    onEachDevice([](Fixture& f) {
        PrRenderScene scene = prRenderSceneCreate(f.render);
        PrRenderEnvironment environment = createEvenEnvironment(f, {0.25f, 0.25f, 0.25f});
        setEnvironment(f, scene, environment);
        f.view(frontView(scene));
        PrVec3 up{0, 1, 0};
        PrVec3 before = prRenderEnvironmentIrradiance(f.render, environment, up);
        checkNear(before, {0.25f, 0.25f, 0.25f}, 1e-3f);
        // A cube of six faces of one texel, each a linear radiance of 2, 1 and 0.5 in floats.
        LateTexels late;
        PrTextureDesc desc{
            .kind = PrGpuTextureKind_Cube,
            .extent = {1, 1},
            .depth = 1,
            .layerCount = 6,
            .levelCount = 1,
            .format = PrGpuFormat_Rgba32F,
            .alpha = PrTextureAlpha_None,
        };
        const float radiance[4] = {2, 1, 0.5f, 1};
        Array<uint8_t> bytes;
        for (uint32_t face = 0; face < 6; ++face)
            bytes.append(PrByteView{reinterpret_cast<const uint8_t*>(radiance), sizeof(radiance)});
        const PrTextureSource* source = late.source(desc, PrByteView{bytes.begin(), bytes.count()});
        prRenderEnvironmentSetSource(f.render, environment, source);
        prTextureSourceRelease(source);
        CHECK(prRenderEnvironmentLoad(f.render, environment).load == PrRenderLoad_Pending);
        f.view(frontView(scene));
        checkNear(prRenderEnvironmentIrradiance(f.render, environment, up), before, 1e-3f);
        // The read completes: the renderer fills the cube, and the next frame shows the light.
        CHECK(late.completeWaiting() == 1);
        CHECK(prRenderEnvironmentWait(f.render, environment).load == PrRenderLoad_Ready);
        f.view(frontView(scene));
        checkNear(prRenderEnvironmentIrradiance(f.render, environment, up), {2, 1, 0.5f}, 2e-2f);
        // A scene scales its environment by channel.
        PrRenderSceneEnvironment tinted = prRenderSceneEnvironmentDefault(environment);
        tinted.scale = {0.5f, 1, 2};
        PrRenderUpdate* update = prRenderUpdateBegin(f.render, scene);
        prRenderSceneEnvironmentSet(update, &tinted);
        prRenderUpdateCommit(update);
        f.view(frontView(scene));
        PrRenderFrameEnvironment frame = prRenderSceneFrameEnvironment(f.render, scene);
        checkNear(frame.scale, {0.5f, 1, 2}, 0);
        prRenderEnvironmentDestroy(f.render, environment);
        prRenderSceneDestroy(f.render, scene);
    });
}

TEST_SUITE_END();
