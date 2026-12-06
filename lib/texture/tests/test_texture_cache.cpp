#include "pr/array.h"
#include "pr/float16.h"
#include "pr/gpu.h"
#include "pr/gpu_memory.h"
#include "pr/mem.h"
#include "pr/task.h"
#include "pr/task_select.h"
#include "pr/texture.h"
#include "pr/texture_cache.h"

#include "tools/harness/texture_await.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

// A source of one level of 2D texels. It counts its reads. A read completes during the call with `status`. If
// `deferred` is set, a read waits until the test completes the waiting reads.
struct Texels {
    PrTextureDesc desc{};
    Array<uint8_t> texels;
    uint32_t reads = 0;
    bool deferred = false;
    PrStatus status = PrStatus_Ok;
    Array<PrTextureRead*> waiting;

    static void read(void* PR_NULLABLE context, PrTextureRead* read) {
        Texels* t = static_cast<Texels*>(context);
        ++t->reads;
        if (t->deferred) {
            t->waiting.push(read);
            return;
        }
        t->complete(read);
    }

    void complete(PrTextureRead* read) {
        if (status == PrStatus_Ok)
            prMemCopy(prTextureReadStorage(read), texels.begin(), texels.count());
        prTextureReadComplete(read, status);
    }

    void completeWaiting() {
        Array<PrTextureRead*> pending = waiting;
        waiting.clear();
        for (PrTextureRead* read : pending)
            complete(read);
    }

    // Returns a source of `extent` texels of `format`. Every texel is the four bytes of `texel`.
    const PrTextureSource* source(PrUVec2 extent, const uint8_t texel[4], PrGpuFormat format = PrGpuFormat_Rgba8,
            PrTextureAlpha alpha = PrTextureAlpha_Premultiplied) {
        desc = prTextureDesc2d(format, extent, alpha);
        texels.clear();
        for (uint32_t i = 0; i < extent.x * extent.y; ++i)
            texels.append(PrByteView{texel, 4});
        PrTextureSourceDesc source{.texture = desc, .read = read, .context = this};
        return prTextureSourceCreate(&source);
    }
};

// Returns a cache of the default description on `device`.
PrTextureCache* defaultCache(PrGpuDevice* device) {
    PrTextureCacheDesc desc = prTextureCacheDescDefault(device);
    return prTextureCacheCreate(&desc);
}

// Counts the calls of the `arrived` callback of a cache.
void countArrival(void* PR_NULLABLE context) {
    ++*static_cast<uint32_t*>(context);
}

// Returns the texel at `at` of a texture of a memory device.
const uint8_t* texelAt(PrGpuDevice* device, PrGpuTexture texture, PrIVec2 at) {
    PrGpuNativeTexture native{};
    REQUIRE(prGpuTextureNative(device, texture, PrGpuNativeTextureKind_Pixels, &native));
    return native.pixels.pixels.data + size_t(at.y) * native.pixels.pixels.stride + size_t(at.x) * 4;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("texture");

TEST_CASE("a cache without an executor realizes a source during the first ask for it, and reads the source once") {
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    // A cache with a budget of zero keeps only the textures whose sources something else holds.
    PrTextureCacheDesc desc = prTextureCacheDescDefault(device);
    desc.budget = 0;
    PrTextureCache* cache = prTextureCacheCreate(&desc);
    Texels texels;
    const uint8_t red[4] = {255, 0, 0, 255};
    const PrTextureSource* source = texels.source({3, 2}, red);
    PrTextureView region{};
    REQUIRE(textureCacheView(cache, source, prTextureCacheAskEncoded(0), &region) == PrTextureCacheState_Ready);
    const PrRect whole{0, 0, 3, 2};
    CHECK(prMemEquals(&region.rect, &whole, sizeof(PrRect)));
    CHECK(region.extent == PrUVec2{3, 2});
    CHECK(region.alpha == PrTextureAlpha_Premultiplied);
    CHECK(prMemEquals(texelAt(device, region.texture, {2, 1}), red, 4));
    PrTextureView again{};
    CHECK(textureCacheView(cache, source, prTextureCacheAskEncoded(0), &again) == PrTextureCacheState_Ready);
    CHECK(again.texture.id == region.texture.id);
    CHECK(texels.reads == 1);
    // Every level is a texture of its own, which the device makes from the texture that the cache holds. The source is
    // not read again.
    PrTextureView levels{};
    REQUIRE(textureCacheView(cache, source, prTextureCacheAskEncoded(PrTextureCacheFlag_Levels), &levels) ==
        PrTextureCacheState_Ready);
    CHECK(levels.texture.id != region.texture.id);
    CHECK(prGpuTextureDesc(device, levels.texture).levels == 2);
    CHECK(texels.reads == 1);
    // The device made the second level from the first.
    PrGpuTexture second{};
    PrGpuTextureViewDesc levelView{
        .kind = PrGpuTextureKind_2d,
        .subresources = PrGpuSubresources{.firstLevel = 1, .levels = 1, .layers = 1},
    };
    REQUIRE(prGpuTextureCreateView(device, levels.texture, &levelView, &second) == PrStatus_Ok);
    CHECK(prMemEquals(texelAt(device, second, {0, 0}), red, 4));
    prGpuTextureRelease(device, second);
    // After every level is realized, an ask for one level also draws from that texture.
    CHECK(textureCacheView(cache, source, prTextureCacheAskEncoded(0), &again) == PrTextureCacheState_Ready);
    CHECK(again.texture.id == levels.texture.id);
    // Both realizations stay while anything else holds the source. They are evicted after only the cache holds the
    // source and no frame asks for them.
    prTextureCacheTrim(cache);
    prTextureCacheTrim(cache);
    CHECK(prTextureCacheInfo(cache).textures == 2);
    prTextureSourceRelease(source);
    prTextureCacheTrim(cache);
    CHECK(prTextureCacheInfo(cache).textures == 0);
    prTextureCacheDestroy(cache);
    prGpuDeviceDestroy(device);
}

TEST_CASE("a realization that arrives later calls the host's arrived function once, and a wait blocks until then") {
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    uint32_t arrivals = 0;
    PrTextureCacheDesc desc = prTextureCacheDescDefault(device);
    desc.arrived = countArrival;
    desc.arrivedContext = &arrivals;
    PrTextureCache* cache = prTextureCacheCreate(&desc);
    Texels texels;
    texels.deferred = true;
    const uint8_t green[4] = {0, 255, 0, 255};
    const PrTextureSource* source = texels.source({2, 2}, green);
    PrTextureView region{};
    CHECK(textureCacheView(cache, source, prTextureCacheAskEncoded(0), &region) == PrTextureCacheState_Pending);
    CHECK(region.texture.id == 0);
    CHECK(textureCacheView(cache, source, prTextureCacheAskEncoded(0), &region) == PrTextureCacheState_Pending);
    CHECK(arrivals == 0);
    texels.completeWaiting();
    CHECK(arrivals == 1);
    CHECK(textureCacheView(cache, source, prTextureCacheAskEncoded(0), &region) == PrTextureCacheState_Ready);
    CHECK(texels.reads == 1);

    // On a pool, the realization arrives later, and a later ask finds it.
    PrTaskPool* pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
    PrTextureCacheDesc pooled = prTextureCacheDescDefault(device);
    pooled.tasks = pool;
    PrTextureCache* onPool = prTextureCacheCreate(&pooled);
    texels.deferred = false;
    PrTextureView waited{};
    CHECK(textureCacheAwait(onPool, source, prTextureCacheAskEncoded(0), &waited) == PrTextureCacheState_Ready);
    CHECK(prMemEquals(texelAt(device, waited.texture, {1, 1}), green, 4));
    prTextureCacheDestroy(onPool);
    prTaskPoolDestroy(pool);
    prTextureSourceRelease(source);
    prTextureCacheDestroy(cache);
    prGpuDeviceDestroy(device);
}

TEST_CASE("a cache keeps a failure while anything holds the failed source, and does not read the source again") {
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    PrTextureCache* cache = defaultCache(device);
    Texels texels;
    texels.status = PrStatus_InvalidData;
    const uint8_t blue[4] = {0, 0, 255, 255};
    const PrTextureSource* source = texels.source({2, 2}, blue);
    PrTextureView region{};
    CHECK(textureCacheView(cache, source, prTextureCacheAskEncoded(0), &region) == PrTextureCacheState_Failed);
    prTextureCacheTrim(cache);
    prTextureCacheTrim(cache);
    CHECK(textureCacheView(cache, source, prTextureCacheAskEncoded(0), &region) == PrTextureCacheState_Failed);
    CHECK(texels.reads == 1);
    prTextureSourceRelease(source);
    prTextureCacheTrim(cache);
    prTextureCacheTrim(cache);
    CHECK(prTextureCacheInfo(cache).textures == 0);
    prTextureCacheDestroy(cache);
    prGpuDeviceDestroy(device);
}

TEST_CASE("a cache over its budget evicts textures that only it holds and no frame has asked for since the last trim, "
        "oldest first") {
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    PrTextureCacheDesc desc = prTextureCacheDescDefault(device);
    // The budget holds two of the test's three textures.
    desc.budget = 2 * 16 * 16 * 4;
    desc.pack = PrTextureCachePack_Never;
    PrTextureCache* cache = prTextureCacheCreate(&desc);
    const uint8_t white[4] = {255, 255, 255, 255};
    Texels first, second, third;
    const PrTextureSource* sources[3] = {
        first.source({16, 16}, white), second.source({16, 16}, white), third.source({16, 16}, white),
    };
    PrTextureView region{};
    for (const PrTextureSource* source : sources)
        REQUIRE(textureCacheView(cache, source, prTextureCacheAskEncoded(0), &region) == PrTextureCacheState_Ready);
    // A texture whose source something else holds stays, whatever the budget.
    prTextureCacheTrim(cache);
    prTextureCacheTrim(cache);
    CHECK(prTextureCacheInfo(cache).textures == 3);
    // After only the cache holds the first and the third source, the first is evicted, because the frame asked for the
    // third. The two textures that remain fit the budget, so the next trim evicts nothing.
    prTextureSourceRelease(sources[0]);
    prTextureSourceRelease(sources[2]);
    textureCacheView(cache, sources[2], prTextureCacheAskEncoded(0), &region);
    prTextureCacheTrim(cache);
    CHECK(prTextureCacheInfo(cache).textures == 2);
    CHECK(prTextureCacheInfo(cache).bytes == 2 * 16 * 16 * 4);
    prTextureCacheTrim(cache);
    CHECK(prTextureCacheInfo(cache).textures == 2);
    textureCacheView(cache, sources[1], prTextureCacheAskEncoded(0), &region);
    CHECK(second.reads == 1);
    CHECK(third.reads == 1);
    prTextureSourceRelease(sources[1]);
    prTextureCacheDestroy(cache);
    prGpuDeviceDestroy(device);
}

TEST_CASE("a cache samples an RGB texture that its source provides as the source made it, for the values it holds") {
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    PrTextureCacheDesc desc = prTextureCacheDescDefault(device);
    desc.pack = PrTextureCachePack_Always;
    PrTextureCache* cache = prTextureCacheCreate(&desc);
    // The provider makes a texture of its own, in Bgra8, which the cache would otherwise convert to Rgba8.
    struct Provider {
        PrGpuTexture made{};
        uint32_t reads = 0;
    } provider;
    PrTextureSourceDesc sourceDesc{
        .texture = prTextureDesc2d(PrGpuFormat_Bgra8, {4, 2}, PrTextureAlpha_None),
        .flags = PrTextureSourceFlag_ProvidesTextures,
        .read = [](void* PR_NULLABLE context, PrTextureRead* read) {
            Provider* p = static_cast<Provider*>(context);
            ++p->reads;
            const PrTextureReadDesc* info = prTextureReadInfo(read);
            REQUIRE(info->device != nullptr);
            CHECK(info->texture.id == 0);
            CHECK(prTextureReadStorage(read) == nullptr);
            PrGpuTextureDesc gpu = prGpuTextureDesc2d(PrGpuFormat_Bgra8, {4, 2}, PrGpuTextureUsageFlag_Sampled);
            REQUIRE(prGpuTextureCreate(info->device, &gpu, &p->made) == PrStatus_Ok);
            prTextureReadCompleteTexture(read, p->made);
        },
        .context = &provider,
    };
    const PrTextureSource* source = prTextureSourceCreate(&sourceDesc);
    PrTextureView region{};
    REQUIRE(textureCacheView(cache, source, prTextureCacheAskEncoded(0), &region) == PrTextureCacheState_Ready);
    CHECK(region.texture.id == provider.made.id);
    CHECK(region.alpha == PrTextureAlpha_None);
    CHECK(region.extent == PrUVec2{4, 2});
    CHECK(prTextureCacheInfo(cache).pages == 0);
    // The texture has the levels that the source gave it, and serves an ask for levels too.
    PrTextureView levels{};
    REQUIRE(textureCacheView(cache, source, prTextureCacheAskEncoded(PrTextureCacheFlag_Levels), &levels) ==
        PrTextureCacheState_Ready);
    CHECK(levels.texture.id == provider.made.id);
    CHECK(levels.levelCount == 1);
    CHECK(provider.reads == 1);
    // Data reads the plain values as stored, as encoded color does, from the same texture. Linear color would need them
    // converted, which the provider's texture is not.
    PrTextureCacheAsk data = prTextureCacheAskEncoded(0);
    data.values = PrTextureValues_Data;
    PrTextureView stored{};
    REQUIRE(textureCacheView(cache, source, data, &stored) == PrTextureCacheState_Ready);
    CHECK(stored.texture.id == provider.made.id);
    CHECK(stored.format == PrGpuFormat_Bgra8);
    CHECK(provider.reads == 1);
    PrTextureCacheAsk color = prTextureCacheAskEncoded(0);
    color.values = PrTextureValues_Color;
    PrTextureView none{};
    CHECK(textureCacheView(cache, source, color, &none) == PrTextureCacheState_Failed);
    CHECK(prTextureCacheStatus(cache, source, color) == PrStatus_NotSupported);
    // A read of its own takes the provider's texture once. A read that no one takes it from releases it.
    PrTextureReadDesc readDesc = prTextureReadDescAll(prTextureSourceDesc(source));
    readDesc.storage = nullptr;
    readDesc.device = device;
    PrTextureRead* read = prTextureReadCreate(source, &readDesc);
    REQUIRE(prTextureReadIsDone(read));
    PrGpuTexture taken = prTextureReadTakeTexture(read);
    CHECK(taken.id == provider.made.id);
    CHECK(prTextureReadTakeTexture(read).id == 0);
    prTextureReadDestroy(read);
    prGpuTextureRelease(device, taken);
    read = prTextureReadCreate(source, &readDesc);
    prTextureReadDestroy(read);
    prTextureSourceRelease(source);
    prTextureCacheDestroy(cache);
    prGpuDeviceDestroy(device);
}

TEST_CASE("a cache packs small sources into a shared page, and frees the page once its slots are evicted") {
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    PrTextureCacheDesc desc = prTextureCacheDescDefault(device);
    desc.pack = PrTextureCachePack_Always;
    desc.budget = 0;
    PrTextureCache* cache = prTextureCacheCreate(&desc);
    const uint8_t red[4] = {255, 0, 0, 255};
    const uint8_t green[4] = {0, 255, 0, 255};
    Texels small, other, large;
    const PrTextureSource* a = small.source({5, 3}, red);
    const PrTextureSource* b = other.source({7, 3}, green);
    const PrTextureSource* big = large.source({300, 2}, red);
    PrTextureView ra{}, rb{}, rbig{};
    REQUIRE(textureCacheView(cache, a, prTextureCacheAskEncoded(0), &ra) == PrTextureCacheState_Ready);
    REQUIRE(textureCacheView(cache, b, prTextureCacheAskEncoded(0), &rb) == PrTextureCacheState_Ready);
    REQUIRE(textureCacheView(cache, big, prTextureCacheAskEncoded(0), &rbig) == PrTextureCacheState_Ready);
    CHECK(ra.texture.id == rb.texture.id);
    CHECK(prRectWidth(ra.rect) == 5);
    CHECK(prRectHeight(rb.rect) == 3);
    CHECK(prRectIsEmpty(prRectIntersect(ra.rect, rb.rect)));
    CHECK(prMemEquals(texelAt(device, ra.texture, {int32_t(ra.rect.left) + 4, int32_t(ra.rect.top) + 2}), red, 4));
    CHECK(prMemEquals(texelAt(device, rb.texture, {int32_t(rb.rect.left), int32_t(rb.rect.top)}), green, 4));
    // A source larger than the largest side that a page holds has a texture of its own.
    CHECK(rbig.texture.id != ra.texture.id);
    PrTextureCacheInfo stats = prTextureCacheInfo(cache);
    CHECK(stats.pages == 1);
    CHECK(stats.slots == 2);
    CHECK(stats.textures == 1);
    // The next source of the same size takes the slot of an evicted source.
    prTextureSourceRelease(a);
    prTextureSourceRelease(big);
    prTextureCacheTrim(cache);
    prTextureCacheTrim(cache);
    CHECK(prTextureCacheInfo(cache).slots == 1);
    CHECK(prTextureCacheInfo(cache).textures == 0);
    Texels reused;
    const PrTextureSource* c = reused.source({5, 3}, green);
    PrTextureView rc{};
    REQUIRE(textureCacheView(cache, c, prTextureCacheAskEncoded(0), &rc) == PrTextureCacheState_Ready);
    CHECK(prMemEquals(&rc.rect, &ra.rect, sizeof(PrRect)));
    prTextureSourceRelease(b);
    prTextureSourceRelease(c);
    prTextureCacheTrim(cache);
    prTextureCacheTrim(cache);
    CHECK(prTextureCacheInfo(cache).pages == 0);
    // A source that is packed after the page was freed gets a slot in a new page.
    Texels later;
    const PrTextureSource* d = later.source({5, 3}, red);
    PrTextureView rd{};
    REQUIRE(textureCacheView(cache, d, prTextureCacheAskEncoded(0), &rd) == PrTextureCacheState_Ready);
    CHECK(prTextureCacheInfo(cache).pages == 1);
    CHECK(prTextureCacheInfo(cache).slots == 1);
    CHECK(prMemEquals(texelAt(device, rd.texture, {int32_t(rd.rect.left) + 4, int32_t(rd.rect.top) + 2}), red, 4));
    prTextureSourceRelease(d);
    prTextureCacheDestroy(cache);
    prGpuDeviceDestroy(device);
}

TEST_CASE("a cache moved to a new device after a loss realizes every source again") {
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    PrTextureCache* cache = defaultCache(device);
    Texels texels;
    const uint8_t red[4] = {255, 0, 0, 255};
    const PrTextureSource* source = texels.source({2, 2}, red);
    PrTextureView region{};
    REQUIRE(textureCacheView(cache, source, prTextureCacheAskEncoded(0), &region) == PrTextureCacheState_Ready);
    prGpuDeviceSimulateLoss(device);
    PrGpuDevice* replaced = prGpuMemoryCreate(nullptr);
    prTextureCacheSetDevice(cache, replaced);
    prGpuDeviceDestroy(device);
    REQUIRE(textureCacheView(cache, source, prTextureCacheAskEncoded(0), &region) == PrTextureCacheState_Ready);
    CHECK(texels.reads == 2);
    CHECK(prMemEquals(texelAt(replaced, region.texture, {1, 1}), red, 4));
    prTextureSourceRelease(source);
    prTextureCacheDestroy(cache);
    prGpuDeviceDestroy(replaced);
}

TEST_CASE("an ask for encoded values gets a texture that a sampler reads without decoding, in the cache's alpha") {
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    PrTextureCacheDesc desc = prTextureCacheDescDefault(device);
    PrTextureCache* cache = prTextureCacheCreate(&desc);
    // A Srgb form realizes as its plain form, with its straight values premultiplied.
    Texels srgb;
    const uint8_t half[4] = {200, 100, 0, 128};
    const PrTextureSource* source = srgb.source({1, 1}, half, PrGpuFormat_Rgba8Srgb, PrTextureAlpha_Straight);
    PrTextureView region{};
    REQUIRE(textureCacheView(cache, source, prTextureCacheAskEncoded(0), &region) == PrTextureCacheState_Ready);
    CHECK(prGpuTextureDesc(device, region.texture).format == PrGpuFormat_Rgba8);
    CHECK(region.alpha == PrTextureAlpha_Premultiplied);
    const uint8_t* texel = texelAt(device, region.texture, {0, 0});
    CHECK(texel[0] == 100);
    CHECK(texel[1] == 50);
    CHECK(texel[3] == 128);
    prTextureSourceRelease(source);
    // Floats are encoded as extended sRGB in half floats.
    Texels floats;
    float linear[4] = {0.2140f, -0.2140f, 1, 1};
    floats.desc = prTextureDesc2d(PrGpuFormat_Rgba32F, PrUVec2{1, 1}, PrTextureAlpha_None);
    floats.texels.append(PrByteView{reinterpret_cast<const uint8_t*>(linear), sizeof(linear)});
    PrTextureSourceDesc wide{.texture = floats.desc, .read = Texels::read, .context = &floats};
    const PrTextureSource* wideSource = prTextureSourceCreate(&wide);
    REQUIRE(textureCacheView(cache, wideSource, prTextureCacheAskEncoded(0), &region) == PrTextureCacheState_Ready);
    CHECK(prGpuTextureDesc(device, region.texture).format == PrGpuFormat_Rgba16F);
    CHECK(region.alpha == PrTextureAlpha_None);
    PrGpuNativeTexture native{};
    REQUIRE(prGpuTextureNative(device, region.texture, PrGpuNativeTextureKind_Pixels, &native));
    PrFloat16 stored[4];
    prMemCopy(stored, native.pixels.pixels.data, sizeof(stored));
    CHECK(prFloat16ToFloat(stored[0]) == doctest::Approx(0.5f).epsilon(0.01));
    CHECK(prFloat16ToFloat(stored[1]) == doctest::Approx(-0.5f).epsilon(0.01));
    prTextureSourceRelease(wideSource);
    prTextureCacheDestroy(cache);
    prGpuDeviceDestroy(device);
}

TEST_SUITE_END();

TEST_CASE("destroying a cache runs none of the realizations that wait, in its queue or in its pool's" *
        doctest::skip(!prThreadSupported())) {
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    PrTaskPool* pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
    PrTextureCacheDesc desc = prTextureCacheDescDefault(device);
    desc.tasks = pool;
    PrTextureCache* cache = prTextureCacheCreate(&desc);
    // The first source's read takes a while on the pool's one thread. Sources asked for at High priority wait in the
    // pool's queue behind it, and the others in the cache's queue. Each of their reads counts.
    struct Counted {
        Atomic<uint32_t> reads;
        static void read(void* PR_NULLABLE context, PrTextureRead* read) {
            static_cast<Counted*>(context)->reads.fetchAdd(1);
            prTextureReadComplete(read, PrStatus_Ok);
        }
        static void slow(void* PR_NULLABLE, PrTextureRead* read) {
            prThreadSleep(30);
            prTextureReadComplete(read, PrStatus_Ok);
        }
    };
    Counted counted;
    counted.reads.store(0);
    const PrTextureDesc texture = prTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{2, 2}, PrTextureAlpha_None);
    PrTextureSourceDesc slowDesc{.texture = texture, .read = Counted::slow};
    const PrTextureSource* slow = prTextureSourceCreate(&slowDesc);
    PrTextureCacheAsk high = prTextureCacheAskEncoded(0);
    high.priority = PrTextureCachePriority_High;
    PrTextureView region{};
    CHECK(textureCacheView(cache, slow, high, &region) == PrTextureCacheState_Pending);
    Array<const PrTextureSource*> sources;
    for (uint32_t i = 0; i < 40; ++i) {
        PrTextureSourceDesc countedDesc{.texture = texture, .read = Counted::read, .context = &counted};
        sources.push(prTextureSourceCreate(&countedDesc));
        PrTextureCacheAsk ask = i % 2 == 0 ? high : prTextureCacheAskEncoded(0);
        CHECK(textureCacheView(cache, sources.last(), ask, &region) == PrTextureCacheState_Pending);
    }
    prTextureCacheDestroy(cache);
    prTaskPoolDestroy(pool);
    CHECK(counted.reads.load() == 0);
    for (const PrTextureSource* source : sources)
        prTextureSourceRelease(source);
    prTextureSourceRelease(slow);
    prGpuDeviceDestroy(device);
}
