// Waiting for the asynchronous work of lib/texture in tests and tools. The libraries never block: a consumer asks,
// draws what there is, and draws again when the work arrives. A test or a capture that needs the finished result drives
// the work here instead. Each helper polls until its work completes (waitUntil).

#pragma once

#include "pr/atomic.h"
#include "pr/texture.h"
#include "pr/texture_cache.h"
#include "pr/texture_catalog.h"

#include "tools/harness/wait.h"

using namespace harness;

PR_ASSUME_NONNULL_BEGIN

namespace harness {

using namespace pr;

// Writes what `texture` holds to `*out`, and releases the caller's reference to it. A null texture holds nothing. The
// view stays valid while the cache keeps the realization, as it does while the source is held.
inline void textureTakeView(const PrTexture* PR_NULLABLE texture, PrTextureView* out) {
    *out = PrTextureView{};
    if (texture == nullptr)
        return;
    prTextureView(texture, out);
    prTextureRelease(texture);
}

// Asks as prTextureCacheRealize does, and writes what the answer's texture holds to `*out`.
inline PrTextureCacheState textureCacheView(PrTextureCache* cache, const PrTextureSource* source, PrTextureCacheAsk ask,
        PrTextureView* out) {
    const PrTexture* texture = nullptr;
    PrTextureCacheState state = prTextureCacheRealize(cache, source, ask, &texture);
    textureTakeView(texture, out);
    return state;
}

// Asks as prTextureCachePlay does, and writes what the answer's texture holds to `*out`.
inline PrTextureCacheState textureCachePlayView(PrTextureCache* cache, const PrTextureSource* source,
        PrTextureCacheAsk ask, const PrTextureTimeline* PR_NULLABLE timeline, PrTextureView* out) {
    const PrTexture* texture = nullptr;
    PrTextureCacheState state = prTextureCachePlay(cache, source, ask, timeline, &texture);
    textureTakeView(texture, out);
    return state;
}

// Asks the cache for `source` at High priority until the ask is Ready or Failed, and returns that state. Writes what
// the texture of a Ready ask holds. A source whose bytes are still arriving is Ready only once the test has delivered
// them.
inline PrTextureCacheState textureCacheAwait(PrTextureCache* cache, const PrTextureSource* source,
        PrTextureCacheAsk ask, PrTextureView* out) {
    ask.priority = PrTextureCachePriority_High;
    PrTextureCacheState state = PrTextureCacheState_Pending;
    waitUntil([&] {
        state = textureCacheView(cache, source, ask, out);
        return state == PrTextureCacheState_Ready || state == PrTextureCacheState_Failed;
    });
    return state;
}

// Waits until no realization of the cache is waiting or in flight.
inline void textureCacheSettle(PrTextureCache* cache) {
    waitUntil([&] {
        PrTextureCacheInfo info = prTextureCacheInfo(cache);
        return info.waiting == 0 && info.inFlight == 0;
    });
}

// Waits until the read completes, and returns its status.
inline PrStatus textureReadAwait(PrTextureRead* read) {
    waitUntil([&] { return prTextureReadIsDone(read); });
    return prTextureReadStatus(read);
}

// What a callback of an open or an upload completes.
struct TextureAwaited {
    Atomic<bool> done;
    PrStatus status = PrStatus_Ok;
    const PrTextureSource* PR_NULLABLE source = nullptr;
    PrTextureView texture{};
};

// Opens `bytes` as prTextureFormatSetOpen does and waits for the source. Returns the open's status. On failure, `*out`
// is null.
inline PrStatus textureOpenAwait(const PrTextureFormatSet* set, const PrBlobSource* bytes, PrStringView name,
        const PrTextureLimits* PR_NULLABLE limits, const PrTextureSource* PR_NULLABLE* PR_NONNULL out) {
    TextureAwaited awaited{};
    awaited.done.store(false);
    prTextureFormatSetOpen(set, bytes, name, limits,
        [](void* PR_NULLABLE context, PrStatus status, const PrTextureSource* PR_NULLABLE source) {
            TextureAwaited& a = *static_cast<TextureAwaited*>(context);
            a.status = status;
            a.source = source;
            a.done.store(true);
        }, &awaited);
    waitUntil([&] { return awaited.done.load(); });
    *out = awaited.source;
    return awaited.status;
}

// Uploads `source` as prTextureUpload does and waits for the texture. Returns the upload's status. On failure, `*out`
// has no GPU texture.
inline PrStatus textureUploadAwait(PrGpuDevice* device, const PrTextureSource* source, PrTextureUploadFlags flags,
        PrStringView name, PrTextureView* out) {
    TextureAwaited awaited{};
    awaited.done.store(false);
    prTextureUpload(device, source, flags, name, [](void* PR_NULLABLE context, PrStatus status, const PrTextureView* texture) {
        TextureAwaited& a = *static_cast<TextureAwaited*>(context);
        a.status = status;
        a.texture = *texture;
        a.done.store(true);
    }, &awaited);
    waitUntil([&] { return awaited.done.load(); });
    *out = awaited.texture;
    return awaited.status;
}

// Asks the catalog for the file at `path` until it is not Pending, and returns its state. Writes the source of a Ready
// name, with a reference for the caller.
inline PrTextureCatalogState textureCatalogAwait(PrTextureCatalog* catalog, PrStringView path,
        const PrTextureSource* PR_NULLABLE* PR_NONNULL out) {
    PrTextureCatalogState state = PrTextureCatalogState_Pending;
    waitUntil([&] {
        state = prTextureCatalogSource(catalog, path, out);
        return state != PrTextureCatalogState_Pending;
    });
    return state;
}

// Waits until the catalog has no open in flight.
inline void textureCatalogSettle(PrTextureCatalog* catalog) {
    waitUntil([&] { return prTextureCatalogOpening(catalog) == 0; });
}

} // namespace harness

PR_ASSUME_NONNULL_END
