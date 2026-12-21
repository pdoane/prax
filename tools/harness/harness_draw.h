// lib/draw in tests: renders on the memory device that the tests share, what a picture draws as text, and a walk of
// what a picture draws, with the place that each item draws in.

#pragma once

#include "pr/draw_cpu.h"
#include "pr/draw_items.h"
#include "pr/draw_picture.h"
#include "pr/draw_place.h"
#include "pr/draw_renderer.h"
#include "pr/draw_renderer_backend.h"
#include "pr/string.h"

#include "tools/harness/harness_textures.h"

PR_ASSUME_NONNULL_BEGIN

using namespace pr;

namespace harness {

// Returns a CPU renderer of lib/draw on the shared memory device, with the glyph decoders `decoders`, which outlive it,
// or null if it cannot be made. The caller destroys the renderer.
inline PrDrawRenderer* PR_NULLABLE harnessCpuRenderer(const PrDrawGlyphDecoderSet* PR_NULLABLE decoders = nullptr) {
    PrDrawRendererOptions options = prDrawRendererOptionsDefault();
    options.glyphDecoders = decoders;
    PrDrawExecutor* executor = nullptr;
    PrDrawRenderer* renderer = nullptr;
    if (prDrawCpuCreate(harnessMemoryDevice(), nullptr, &executor) == PrStatus_Ok)
        prDrawRendererCreate(executor, &options, &renderer);
    return renderer;
}

// Returns a CPU renderer of lib/draw on the shared memory device, which lives as long as the process, for writers to
// rasterize with (PrDrawWriterOptions::rasterizer).
inline PrDrawRenderer* harnessRasterizer() {
    static PrDrawRenderer* renderer = harnessCpuRenderer();
    return renderer;
}

// Returns a Texture source of `rect` of the image's texels, realized in the cache of the shared memory device, with
// every mip level if `flags` has PrTextureCacheFlag_Levels. Returns a source that draws nothing if the image does not
// realize. The cache holds the texture until its next trim, and a picture that records the source holds it from then
// on.
inline PrDrawSource harnessMemoryTexture(const PrTextureSource* image, PrRect rect, PrTextureCacheFlags flags = 0) {
    PrTextureView view{};
    PrTextureCacheAsk ask = prTextureCacheAskEncoded(flags);
    if (textureCacheAwait(harnessMemoryTextures(), image, ask, &view) != PrTextureCacheState_Ready)
        return PrDrawSource{};
    const PrTexture* texture = nullptr;
    prTextureCacheRealize(harnessMemoryTextures(), image, ask, &texture);
    PrDrawSource source = prDrawSourceTexture(texture, rect, 0);
    prTextureRelease(texture);
    return source;
}

// Renders `play` over `pixels` with a CPU renderer of lib/draw on the shared memory device, without a glyph decoder
// (prDrawRendererRenderPixels). The renderer is made for the render, so that it keeps nothing of the play after it.
inline PrStatus harnessRenderPlay(const PrDrawPlay& play, PrPixels pixels, PrPixelFormat format = PrPixelFormat_Rgba8) {
    PrDrawRenderer* renderer = harnessCpuRenderer();
    if (renderer == nullptr)
        return PrStatus_NotSupported;
    PrStatus status = prDrawRendererRenderPixels(renderer, &play, pixels, format);
    prDrawRendererDestroy(renderer);
    return status;
}

// Renders `picture` over `pixels`, as harnessRenderPlay renders a play.
inline PrStatus harnessRenderPicture(const PrDrawPicture* picture, PrPixels pixels,
        PrPixelFormat format = PrPixelFormat_Rgba8) {
    PrDrawPlay play{.picture = picture};
    return harnessRenderPlay(play, pixels, format);
}

// Returns what `picture` draws as text (prDrawPictureDump).
inline String harnessPictureDump(const PrDrawPicture* picture) {
    return String::adopt(prDrawPictureDump(picture));
}

// Calls `visit(item, place)` with each item of `items` and, in their place, the items of each scope and of each picture
// that an Embed item plays, a scope before what it holds. `place` is where the item draws (PrDrawPlace). A Transform
// item is reported in the place around it.
template <typename Visit>
void harnessWalkItems(PrDrawItems items, const PrDrawPlace& place, Visit&& visit) {
    for (PrDrawItem item : items) {
        visit(item, place);
        switch (prDrawItemKind(item)) {
            case PrDrawItemKind_Embed: {
                const PrDrawItemEmbedDraw& embed = *prDrawItemEmbed(item);
                PrDrawPlace moved = prDrawPlaceMoved(&place, embed.offset);
                harnessWalkItems(prDrawPictureItems(embed.picture), moved, visit);
                break;
            }
            case PrDrawItemKind_Transform: {
                PrDrawPlace inside = prDrawPlacePush(&place, prDrawItemTransform(item));
                harnessWalkItems(prDrawItemChildren(item), inside, visit);
                break;
            }
            default:
                if (prDrawItemIsScope(item))
                    harnessWalkItems(prDrawItemChildren(item), place, visit);
                break;
        }
    }
}

// Calls `visit(item, place)` with each item that `picture` draws at the root (harnessWalkItems).
template <typename Visit>
void harnessWalkPicture(const PrDrawPicture* picture, Visit&& visit) {
    PrDrawPlace root = prDrawPlaceFromDAffine2(PrDAffine2{1, 0, 0, 1, 0, 0});
    harnessWalkItems(prDrawPictureItems(picture), root, visit);
}

} // namespace harness

PR_ASSUME_NONNULL_END
