// The texture cache and sources whose pictures change: the picture that an ask to play is answered with on each
// timeline at each time, the arrivals that make consumers ask again, asks that do not play, what the cache asks the
// source, and what a trim stops and frees.

#include "pr/gpu.h"
#include "pr/gpu_memory.h"
#include "pr/mem.h"
#include "pr/notifier.h"
#include "pr/texture.h"
#include "pr/texture_cache.h"

#include "tools/harness/harness_clock.h"
#include "tools/harness/texture_await.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// Returns a source of 4 by 4 texels whose every byte is `value`.
const PrTextureSource* filled(uint8_t value) {
    uint8_t texels[4 * 4 * 4];
    prMemFill(texels, value, sizeof(texels));
    return prTextureSourceCreateCopy(PrPixelView{texels, 16, {4, 4}}, PrPixelFormat_Rgba8,
        PrTextureAlpha_Premultiplied);
}

// A source of 4 by 4 texels that shows three pictures in turn, one second each, forever. Every byte of picture `i` is
// 10 * (i + 1). The source counts the times that it is asked what it shows.
struct Flip {
    uint32_t asked = 0;
    uint32_t made = 0;                  // the pictures after the first that the source has made

    static void read(void* PR_NULLABLE, PrTextureRead* read) {
        prMemFill(prTextureReadStorage(read), 10, 4 * 4 * 4);
        prTextureReadComplete(read, PrStatus_Ok);
    }

    static void show(void* PR_NULLABLE context, double time, PrTextureShow* out) {
        Flip* flip = static_cast<Flip*>(context);
        ++flip->asked;
        uint32_t second = time > 0 ? uint32_t(time) : 0;
        uint32_t index = second % 3;
        out->serial = index;
        out->next = double(second + 1);
        if (index == 0)
            return;
        out->picture = filled(uint8_t(10 * (index + 1)));
        ++flip->made;
    }

    const PrTextureSource* source() {
        PrTextureSourceDesc desc{
            .texture = prTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{4, 4}, PrTextureAlpha_Premultiplied),
            .read = read,
            .show = show,
            .context = this,
        };
        return prTextureSourceCreate(&desc);
    }
};

// A source that changes when it is told to, as an image whose bytes arrive does: it shows `revision` until it is told
// that it is done, when it shows its own picture and says that it never changes again. It counts the times that it is
// asked what it shows.
struct Revised {
    PrNotifier* notifier = prNotifierCreate();
    uint32_t revision = 0;
    bool done = false;
    uint32_t asked = 0;

    static void read(void* PR_NULLABLE, PrTextureRead* read) {
        prMemFill(prTextureReadStorage(read), 200, 4 * 4 * 4);
        prTextureReadComplete(read, PrStatus_Ok);
    }

    static void show(void* PR_NULLABLE context, double, PrTextureShow* out) {
        Revised* revised = static_cast<Revised*>(context);
        ++revised->asked;
        if (revised->done)
            return;
        out->serial = revised->revision + 1;
        out->notifies = true;
        out->complete = false;
        out->picture = filled(uint8_t(revised->revision + 1));
    }

    // Shows the next revision, or the final picture, and notifies.
    void advance(bool last) {
        ++revision;
        done = last;
        prNotifierNotify(notifier);
    }

    const PrTextureSource* source() {
        PrTextureSourceDesc desc{
            .texture = prTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{4, 4}, PrTextureAlpha_Premultiplied),
            .read = read,
            .show = show,
            .notifier = notifier,
            .context = this,
        };
        return prTextureSourceCreate(&desc);
    }

    ~Revised() { prNotifierRelease(notifier); }
};

// Returns the first byte of the region's texels on the memory device.
uint8_t firstByte(PrGpuDevice* device, const PrTextureView& region) {
    PrGpuNativeTexture native{};
    REQUIRE(prGpuTextureNative(device, region.texture, PrGpuNativeTextureKind_Pixels, &native));
    return native.pixels.pixels.data[size_t(region.rect.top) * native.pixels.pixels.stride + size_t(region.rect.left) * 4];
}

// Asks to play `source` on `timeline`. Returns the state and what the answer's texture holds.
PrTextureCacheState playOf(PrTextureCache* cache, const PrTextureSource* source, PrTextureView* region,
        const PrTextureTimeline* PR_NULLABLE timeline = nullptr) {
    return textureCachePlayView(cache, source, prTextureCacheAskEncoded(0), timeline, region);
}

// Counts the arrivals that a cache reports to its host.
void countArrival(void* PR_NULLABLE context) {
    ++*static_cast<uint32_t*>(context);
}

// Returns a cache on `device` without a pool, which realizes inside the ask, and with a texture for each picture.
// Reports arrivals to `arrived` if it is not null.
PrTextureCache* cacheOn(PrGpuDevice* device, uint32_t* PR_NULLABLE arrived = nullptr) {
    PrTextureCacheDesc desc = prTextureCacheDescDefault(device);
    desc.pack = PrTextureCachePack_Never;
    if (arrived != nullptr) {
        desc.arrived = countArrival;
        desc.arrivedContext = arrived;
    }
    return prTextureCacheCreate(&desc);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("texture cache plays");

TEST_CASE("a timeline is a time that runs at a rate from a time of the host") {
    PrTextureTimeline a = prTextureTimelineCreate(manualTime(10000));
    PrTextureTimeline b = prTextureTimelineCreate(manualTime(10000));
    CHECK(a.id != 0);
    CHECK(a.id != b.id);
    CHECK(prTextureTimelineAt(&a, manualTime(12500)) == 2.5);
    CHECK(prTextureTimelineHostTime(&a, 4) == manualTime(14000));
    prTextureTimelineSetRate(&a, manualTime(12000), 0);
    CHECK(prTextureTimelineAt(&a, manualTime(20000)) == 2);
    CHECK(prClockTimeIsNone(prTextureTimelineHostTime(&a, 3)));
    CHECK(prTextureTimelineHostTime(&a, 1) == manualTime(12000));
    prTextureTimelineSetRate(&a, manualTime(20000), 2);
    CHECK(prTextureTimelineAt(&a, manualTime(21000)) == 4);
    prTextureTimelineSeek(&a, manualTime(30000), 0.5);
    CHECK(prTextureTimelineAt(&a, manualTime(30250)) == 1);
}

TEST_CASE("a cache answers an ask to play with the picture that the source shows at the time of the timeline") {
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    PrTextureCache* cache = cacheOn(device);
    Flip flip;
    const PrTextureSource* source = flip.source();
    CHECK(prTextureSourceChanges(source));
    PrTextureCacheAsk ask = prTextureCacheAskEncoded(0);
    PrTextureView region{};

    // A cache whose time was never set stands still, so no picture is due.
    REQUIRE(playOf(cache, source, &region) == PrTextureCacheState_Ready);
    CHECK(firstByte(device, region) == 10);
    CHECK(flip.asked == 1);
    CHECK(prClockTimeIsNone(prTextureCacheNextFrame(cache)));

    // The cache's own timeline starts at the first ask once the cache has a time.
    prTextureCacheSetTime(cache, manualTime(0));
    REQUIRE(playOf(cache, source, &region) == PrTextureCacheState_Ready);
    CHECK(prTextureCacheNextFrame(cache) == manualTime(1000));

    // The source is asked once for a picture, however often consumers ask before the next is due.
    prTextureCacheSetTime(cache, manualTime(250));
    REQUIRE(playOf(cache, source, &region) == PrTextureCacheState_Ready);
    REQUIRE(playOf(cache, source, &region) == PrTextureCacheState_Ready);
    CHECK(flip.asked == 1);
    prTextureCacheTrim(cache);

    // A time before the next picture is no arrival. The time of the next picture is one, so that consumers ask.
    uint64_t arrivals = prTextureCacheArrivals(cache);
    prTextureCacheSetTime(cache, manualTime(750));
    CHECK(prTextureCacheArrivals(cache) == arrivals);
    REQUIRE(playOf(cache, source, &region) == PrTextureCacheState_Ready);
    prTextureCacheTrim(cache);
    prTextureCacheSetTime(cache, manualTime(1500));
    CHECK(prTextureCacheArrivals(cache) != arrivals);
    REQUIRE(playOf(cache, source, &region) == PrTextureCacheState_Ready);
    CHECK(firstByte(device, region) == 20);
    CHECK(prTextureCacheNextFrame(cache) == manualTime(2000));
    prTextureCacheTrim(cache);

    // An ask that does not play gets the source's own picture, and does not ask the source.
    uint32_t asked = flip.asked;
    REQUIRE(textureCacheView(cache, source, ask, &region) == PrTextureCacheState_Ready);
    CHECK(firstByte(device, region) == 10);
    CHECK(flip.asked == asked);

    // After the last picture, the first shows again.
    prTextureCacheSetTime(cache, manualTime(2500));
    REQUIRE(playOf(cache, source, &region) == PrTextureCacheState_Ready);
    CHECK(firstByte(device, region) == 30);
    prTextureCacheTrim(cache);
    prTextureCacheSetTime(cache, manualTime(3500));
    REQUIRE(playOf(cache, source, &region) == PrTextureCacheState_Ready);
    CHECK(firstByte(device, region) == 10);

    prTextureCacheDestroy(cache);
    prTextureSourceRelease(source);
    prGpuDeviceDestroy(device);
}

TEST_CASE("one source plays on two timelines at once, which pause and seek apart and share the pictures they show") {
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    PrTextureCache* cache = cacheOn(device);
    Flip flip;
    const PrTextureSource* source = flip.source();
    PrTextureView region{};
    PrTextureCacheAsk ask = prTextureCacheAskEncoded(0);

    // Two timelines started a second apart show different pictures at the same time of the cache.
    PrTextureTimeline early = prTextureTimelineCreate(manualTime(0));
    PrTextureTimeline late = prTextureTimelineCreate(manualTime(1000));
    prTextureCacheSetTime(cache, manualTime(1500));
    REQUIRE(playOf(cache, source, &region, &early) == PrTextureCacheState_Ready);
    CHECK(firstByte(device, region) == 20);
    PrGpuTexture earlyTexture = region.texture;
    REQUIRE(playOf(cache, source, &region, &late) == PrTextureCacheState_Ready);
    CHECK(firstByte(device, region) == 10);
    // A row of thumbnails, which does not play, shows the first picture whatever the timelines show.
    REQUIRE(textureCacheView(cache, source, ask, &region) == PrTextureCacheState_Ready);
    CHECK(firstByte(device, region) == 10);
    prTextureCacheTrim(cache);

    // Pausing the early timeline holds its picture while the late one plays on.
    prTextureTimelineSetRate(&early, manualTime(1500), 0);
    prTextureCacheSetTime(cache, manualTime(2500));
    REQUIRE(playOf(cache, source, &region, &early) == PrTextureCacheState_Ready);
    CHECK(firstByte(device, region) == 20);
    CHECK(region.texture.id == earlyTexture.id);
    // The late timeline now shows the picture that the early one shows. The two share its texture, though the source
    // made the picture again for the second timeline.
    REQUIRE(playOf(cache, source, &region, &late) == PrTextureCacheState_Ready);
    CHECK(firstByte(device, region) == 20);
    CHECK(region.texture.id == earlyTexture.id);
    // A paused timeline adds no time at which the cache draws again.
    CHECK(prTextureCacheNextFrame(cache) == manualTime(3000));
    prTextureCacheTrim(cache);

    // Seeking back shows the earlier picture, however far the timeline had played.
    prTextureTimelineSeek(&late, manualTime(2500), 0.25);
    REQUIRE(playOf(cache, source, &region, &late) == PrTextureCacheState_Ready);
    CHECK(firstByte(device, region) == 10);
    REQUIRE(playOf(cache, source, &region, &early) == PrTextureCacheState_Ready);
    CHECK(firstByte(device, region) == 20);

    prTextureCacheDestroy(cache);
    prTextureSourceRelease(source);
    prGpuDeviceDestroy(device);
}

TEST_CASE("a source that notifies is asked again, and once it says that it never changes, it is not asked again") {
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    uint32_t arrived = 0;
    PrTextureCache* cache = cacheOn(device, &arrived);
    Revised revised;
    const PrTextureSource* source = revised.source();
    PrTextureView region{};

    // A picture that is not complete is answered as Partial, and adds no time at which the cache draws again.
    REQUIRE(playOf(cache, source, &region) == PrTextureCacheState_Partial);
    CHECK(firstByte(device, region) == 1);
    CHECK(prClockTimeIsNone(prTextureCacheNextFrame(cache)));
    REQUIRE(playOf(cache, source, &region) == PrTextureCacheState_Partial);
    CHECK(revised.asked == 1);

    // A notification is an arrival, and the next ask asks the source again.
    uint64_t arrivals = prTextureCacheArrivals(cache);
    uint32_t reported = arrived;
    revised.advance(false);
    CHECK(arrived == reported + 1);
    CHECK(prTextureCacheArrivals(cache) != arrivals);
    REQUIRE(playOf(cache, source, &region) == PrTextureCacheState_Partial);
    CHECK(firstByte(device, region) == 2);
    CHECK(revised.asked == 2);
    prTextureCacheTrim(cache);

    // The final picture is the source's own, so it shares the texture of an ask that does not play.
    revised.advance(true);
    REQUIRE(playOf(cache, source, &region) == PrTextureCacheState_Ready);
    CHECK(firstByte(device, region) == 200);
    PrTextureView still{};
    REQUIRE(textureCacheView(cache, source, prTextureCacheAskEncoded(0), &still) == PrTextureCacheState_Ready);
    CHECK(still.texture.id == region.texture.id);

    // From then on, asks and frames cost the source nothing, and the cache wakes the host for nothing.
    uint32_t asked = revised.asked;
    arrivals = prTextureCacheArrivals(cache);
    for (uint32_t frame = 0; frame < 100; ++frame) {
        prTextureCacheSetTime(cache, manualTime(frame * 100));
        REQUIRE(playOf(cache, source, &region) == PrTextureCacheState_Ready);
        prTextureCacheTrim(cache);
    }
    CHECK(revised.asked == asked);
    CHECK(prTextureCacheArrivals(cache) == arrivals);
    CHECK(prClockTimeIsNone(prTextureCacheNextFrame(cache)));

    prTextureCacheDestroy(cache);
    prTextureSourceRelease(source);
    prGpuDeviceDestroy(device);
}

TEST_CASE("a source that nothing asks for any more stops, and the textures of the pictures that are past are freed") {
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    PrTextureCache* cache = cacheOn(device);
    Flip flip;
    const PrTextureSource* source = flip.source();
    PrTextureView region{};
    PrTextureTimeline timeline = prTextureTimelineCreate(manualTime(0));
    // The source plays through four pictures, a frame for each.
    for (uint32_t second = 0; second < 4; ++second) {
        prTextureCacheSetTime(cache, manualTime(second * 1000 + 500));
        REQUIRE(playOf(cache, source, &region, &timeline) == PrTextureCacheState_Ready);
        prTextureCacheTrim(cache);
    }
    // The cache keeps the first picture, the picture that shows and the one before it. The budget is not what frees the
    // others: the cache is far under it.
    CHECK(flip.made == 2);
    CHECK(prTextureCacheInfo(cache).textures <= 3);
    CHECK(prTextureCacheNextFrame(cache) == manualTime(4000));

    // The source plays for a second after the last ask for it, so a frame without an ask does not stop it.
    prTextureCacheSetTime(cache, manualTime(3750));
    prTextureCacheTrim(cache);
    prTextureCacheTrim(cache);
    CHECK(prTextureCacheNextFrame(cache) == manualTime(4000));
    // After that second it stops. Nothing is due any more, and a later time is no arrival.
    prTextureCacheSetTime(cache, manualTime(5000));
    prTextureCacheTrim(cache);
    CHECK(prClockTimeIsNone(prTextureCacheNextFrame(cache)));
    uint64_t arrivals = prTextureCacheArrivals(cache);
    prTextureCacheSetTime(cache, manualTime(9000));
    CHECK(prTextureCacheArrivals(cache) == arrivals);
    prTextureCacheTrim(cache);
    CHECK(prTextureCacheInfo(cache).textures == 1);

    // The cache moves to another device with a source playing, and plays it there at the same picture, without asking
    // the source again.
    prTextureCacheSetTime(cache, manualTime(10500));
    REQUIRE(playOf(cache, source, &region, &timeline) == PrTextureCacheState_Ready);
    CHECK(firstByte(device, region) == 20);
    uint32_t asked = flip.asked;
    PrGpuDevice* next = prGpuMemoryCreate(nullptr);
    prTextureCacheSetDevice(cache, next);
    REQUIRE(playOf(cache, source, &region, &timeline) == PrTextureCacheState_Ready);
    CHECK(firstByte(next, region) == 20);
    CHECK(flip.asked == asked);

    prTextureCacheDestroy(cache);
    prTextureSourceRelease(source);
    prGpuDeviceDestroy(next);
    prGpuDeviceDestroy(device);
}

TEST_CASE("a picture in fewer texels than its source plays in the texels of the source, as a preview does") {
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    PrTextureCacheDesc desc = prTextureCacheDescDefault(device);
    PrTextureCache* cache = prTextureCacheCreate(&desc);
    // A source of 8 by 8 texels, as a video displays, whose picture comes in 4 by 4, as a smaller rendition does.
    PrTextureSourceDesc sourceDesc{
        .texture = prTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{8, 8}, PrTextureAlpha_Premultiplied),
        .read = [](void* PR_NULLABLE, PrTextureRead* read) { prTextureReadComplete(read, PrStatus_NotSupported); },
        .show = [](void* PR_NULLABLE, double, PrTextureShow* out) {
            out->picture = filled(30);
            out->serial = 1;
        },
    };
    const PrTextureSource* source = prTextureSourceCreate(&sourceDesc);
    PrTextureView region{};
    REQUIRE(playOf(cache, source, &region) == PrTextureCacheState_Ready);
    CHECK(region.source == PrUVec2{8, 8});
    // The whole of the source is the whole of the picture's texels.
    PrRect whole = prTextureViewRect(&region, PrRect{0, 0, 8, 8}, 0);
    CHECK(prMemEquals(&whole, &region.rect, sizeof(PrRect)));
    CHECK(region.rect.right - region.rect.left == 4);
    prTextureSourceRelease(source);
    prTextureCacheDestroy(cache);
    prGpuDeviceDestroy(device);
}

TEST_CASE("a texture that a consumer keeps follows the picture of its timeline, and animates, without another ask") {
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    PrTextureCache* cache = cacheOn(device);
    Flip flip;
    const PrTextureSource* source = flip.source();
    const PrTexture* kept = nullptr;
    REQUIRE(prTextureCachePlay(cache, source, prTextureCacheAskEncoded(0), nullptr, &kept) ==
        PrTextureCacheState_Ready);
    PrTextureView view{};
    prTextureView(kept, &view);
    CHECK(firstByte(device, view) == 10);
    CHECK((prTextureFlags(kept) & PrTextureFlag_Animates) != 0);
    uint64_t arrivals = prTextureCacheArrivals(cache);
    // The host's frames move the time on. Nothing asks again, and the texture holds the next picture, which is an
    // arrival, so that the host draws again.
    prTextureCacheSetTime(cache, manualTime(500));
    CHECK(prTextureCacheArrivals(cache) == arrivals);
    prTextureCacheTrim(cache);
    prTextureCacheSetTime(cache, manualTime(1500));
    prTextureView(kept, &view);
    CHECK(firstByte(device, view) == 20);
    CHECK(prTextureCacheArrivals(cache) != arrivals);
    // The same ask answers with the same texture.
    const PrTexture* again = nullptr;
    REQUIRE(prTextureCachePlay(cache, source, prTextureCacheAskEncoded(0), nullptr, &again) ==
        PrTextureCacheState_Ready);
    CHECK(again == kept);
    prTextureRelease(again);
    // A texture that outlives the cache holds nothing, and no GPU texture of the device.
    prTextureCacheDestroy(cache);
    prTextureView(kept, &view);
    CHECK(view.texture.id == 0);
    prTextureRelease(kept);
    prTextureSourceRelease(source);
    prGpuDeviceDestroy(device);
}

TEST_CASE("a texture of a source whose picture never changes does not animate, played or realized") {
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    PrTextureCache* cache = cacheOn(device);
    const PrTextureSource* still = filled(30);
    const PrTexture* played = nullptr;
    REQUIRE(prTextureCachePlay(cache, still, prTextureCacheAskEncoded(0), nullptr, &played) ==
        PrTextureCacheState_Ready);
    CHECK((prTextureFlags(played) & PrTextureFlag_Animates) == 0);
    const PrTexture* realized = nullptr;
    REQUIRE(prTextureCacheRealize(cache, still, prTextureCacheAskEncoded(0), &realized) == PrTextureCacheState_Ready);
    CHECK((prTextureFlags(realized) & PrTextureFlag_Animates) == 0);
    prTextureRelease(realized);
    prTextureRelease(played);
    prTextureCacheDestroy(cache);
    prTextureSourceRelease(still);
    prGpuDeviceDestroy(device);
}

TEST_SUITE_END();
