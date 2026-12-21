// Backgrounds: the background layers that a tree interns for its decoration groups, and how they paint.
//
// css-backgrounds-3 - https://drafts.csswg.org/css-backgrounds-3/
// css-images-4 - https://drafts.csswg.org/css-images-4/

#pragma once

#include "pr/draw.h"
#include "pr/draw_picture.h"
#include "pr/hash_index.h"
#include "pr/layout_style.h"
#include "pr/raw_array.h"
#include "pr/texture_cache.h"

#include "layout/src/layout_value.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// An ask made by a recording of the tree, or awaited by a picture that it draws, for a version that had not arrived. A
// recording draws the texture that the cache answered with, which the cache keeps current, so it is not recorded again.
struct LayoutTextureAsk {
    const PrTextureSource* image;       // the tree's textures hold a reference
    PrTextureCacheAsk ask;
    bool plays;                         // the ask plays an image that changes over time
    PrTextureTimeline timeline;         // the timeline that it plays on, or a zero id for the cache's own
};

// What a painter of a background, mask or mask-border layer drew at one extent, which the tree's paints draw again in
// place of calling the painter. The drawing holds a reference to the painter's context, so that no other painter takes
// the context's address while the drawing names it.
struct LayoutPainterDrawing {
    PrLayoutPainter painter;
    PrVec2 extent;                      // px
    const PrDrawPicture* picture;       // with a reference that the drawing holds
    uint64_t generation;                // the cache's generation when the painter drew, or zero without a cache
    uint32_t hash;                      // of the painter's context and function and the extent
    uint32_t used;                      // the last paint that drew it (LayoutPainterDrawings::paint)
};

// What identifies the picture of a mask layer whose image is a kept drawing of a painter
// (layoutBackgroundLayerPicture), as its bytes are compared: the drawing, which the picture holds, and everything that
// places it in the layer's boxes.
PR_NO_PADDING_BEGIN
struct LayoutPlacedKey {
    const PrDrawPicture* drawing;
    PrRect rect;                        // what the layer paints
    PrRect tile;                        // where one copy of the drawing is
    PrVec2 size;                        // the extent that the painter drew at
    PrVec2 spacing;                     // the gaps between copies
    PrCornerRect clip;                  // the curve that clips the layer if `rounded` is set, and zeros otherwise
    uint8_t repeatsX;
    uint8_t repeatsY;
    uint8_t sampling;
    uint8_t composite;
    uint8_t blendMode;
    uint8_t rounded;
    uint8_t _pad[2];
};
PR_NO_PADDING_END

// A picture of a mask layer whose image is a kept drawing of a painter, which the tree's paints reuse while the drawing
// and its placement are the same.
struct LayoutPlacedDrawing {
    LayoutPlacedKey key;
    const PrDrawPicture* picture;       // with a reference that the entry holds
    uint32_t hash;                      // of `key`
    uint32_t used;                      // the last paint that drew it (LayoutPainterDrawings::paint)
};

// The drawings that the painters of a tree's background, mask and mask-border layers made, by painter and extent.
// Recording a box again records its layers again, and a kept drawing keeps its id (prDrawPictureId), so that a renderer
// that keeps what it rendered of a picture renders that layer once. Boxes that show one painter at one extent share its
// drawing.
//
// A drawing is kept only while the painter would draw the same: until its revision changes
// (prLayoutTreeRepaintPainters), while the cache is the one that it drew from, in the same generation, and only if it
// awaits no texture and draws no root of the tree. A painter that does not share its context is never kept, since its
// context's address may come to name another painter. A drawing that no paint drew in kLayoutPainterMaxIdlePaints
// paints is dropped, and so is the least recently drawn one once there are kLayoutPainterMaxDrawings.
struct LayoutPainterDrawings {
    RawArray<LayoutPainterDrawing> entries;
    HashIndex index;                    // over `entries`, by LayoutPainterDrawing::hash
    uint32_t paint;                     // the paint being made, as the tree counts its paints

    // The pictures of mask layers that draw kept drawings, which a mask reads as its own source, so that the mask's
    // picture keeps its id too. They follow the drawings' rules of lifetime.
    RawArray<LayoutPlacedDrawing> placed;
    HashIndex placedIndex;              // over `placed`, by LayoutPlacedDrawing::hash

    // True while a recording calls every painter again and keeps nothing, as verification's recording does.
    bool bypass;

    // Set when a painter draws a root of the tree (prLayoutNodeDraw), whose drawing changes without the painter's
    // revision.
    bool drewRoot;
};

// What a tree's recordings draw from, and record with: its host's cache of textures (prLayoutTreeSetTextures), the asks
// that the tree's recordings wait for, the drawings of the tree's painters, and the recorders that record pictures
// apart from a paint's own. A recording draws an image's texture whether or not it has arrived, and the texture draws
// what it holds. The tree asks again for each texture that has not arrived until it does, since a trim of the cache
// cancels a realization that no ask in a frame requested (layoutTexturesRefresh).
struct LayoutTextures {
    PrTextureCache* PR_NULLABLE cache;
    float pixelRatio;                   // the tree's target pixels per px, which sets the detail that an image needs
    uint64_t generation;                // the generation of the cache that the tree's recordings drew from
    RawArray<LayoutTextureAsk> waiting; // the pending asks, each listed once
    LayoutPainterDrawings drawings;
    RawArray<PrDrawRecorder*> recorders; // idle
};

// One interned list of background layers. Their images point to copies that the entry owns (layoutImageCopy).
struct LayoutBackground {
    PrLayoutBackgroundLayer* PR_NULLABLE layers;    // null while the entry is free, and for the empty list at index 0
    uint32_t count;
    RawArray<uint8_t> key;                             // the bytes that equal lists share (backgroundKey)
    uint32_t hash;
    uint32_t references;                            // number of decoration groups that name it
    bool blends;                                    // a layer blends (layoutBackgroundBlends)
};

// The background layers of a tree's styles. Index 0 is the empty list, which is never freed. An index names its entry
// until the entry is freed.
struct LayoutBackgrounds {
    RawArray<LayoutBackground> entries;
    RawArray<uint32_t> free;           // freed indices, which interning reuses
    HashIndex index;
    RawArray<uint32_t> candidates;     // same as LayoutTable::candidates
};

// Prepares the table with the empty list at index 0.
void layoutBackgroundsInit(LayoutBackgrounds* backgrounds);

// Interns `count` layers as prLayoutBackgroundIntern defines. An entry that it adds holds references to the compounds
// that its lengths name, and to its images and lists.
PrLayoutBackgroundIndex layoutBackgroundsIntern(LayoutBackgrounds* backgrounds, LayoutCompounds* compounds,
    const PrLayoutBackgroundLayer* layers, uint32_t count);

// Returns the entry at `index`.
inline const LayoutBackground& layoutBackgroundAt(const LayoutBackgrounds* backgrounds, PrLayoutBackgroundIndex index) {
    PR_ASSERT(index < backgrounds->entries.count);
    return backgrounds->entries.data[index];
}

// Adds `delta` to the references of the entry at `index`.
void layoutBackgroundsCount(LayoutBackgrounds* backgrounds, PrLayoutBackgroundIndex index, uint32_t delta);

// Frees the entries that no group names, of those listed as candidates, and releases what they hold.
void layoutBackgroundsCollect(LayoutBackgrounds* backgrounds, LayoutCompounds* compounds);

// Returns true if every live entry that no group names is listed as a candidate.
bool layoutBackgroundsVerify(const LayoutBackgrounds* backgrounds);

// Frees every entry and the table's memory.
void layoutBackgroundsReset(LayoutBackgrounds* backgrounds);

// Appends the bytes that identify `count` layers to `key`: every field that painting reads, a gradient's stops and a
// filter list's items in place of the pointers to them, an image's or list's address, and a painter's function and
// context. Equal layers append equal bytes.
void layoutBackgroundKey(RawArray<uint8_t>& key, const PrLayoutBackgroundLayer* layers, uint32_t count);

// Adds `delta` to the references of what `count` layers name: the compounds of their lengths, their images and lists,
// the contexts of their painters that share them, and the sources of their filter lists. A list that a layer names is
// frozen when it gains a reference.
void layoutBackgroundCountLayers(LayoutCompounds* compounds, const PrLayoutBackgroundLayer* layers, uint32_t count,
    uint32_t delta);

// The boxes of a box whose background paints, in the space of the list it paints into. `area` is where a layer paints,
// if it is not empty, in place of the box that the layer's clip names: the canvas, for the root's background.
struct LayoutBackgroundBoxes {
    PrRect boxes[3];                // by PrLayoutVisualBox
    PrRect area;

    // If `rounded`, the boxes with their corners, by PrLayoutVisualBox, which the background is clipped to the curves
    // of (css-backgrounds-3/#corner-clipping). Otherwise every corner is square.
    PrCornerRect shapes[3];
    bool rounded;
};

// Records `g` over `rect`, in a gradient box of `box`. `compounds` resolves the compound lengths that `g` names, if
// any.
void layoutBackgroundDrawGradient(const LayoutCompounds* PR_NULLABLE compounds, const PrLayoutGradient& g, PrRect box,
    PrRect rect, PrDrawEdges edges, PrDrawRecorder* recorder);

// A background layer that paints as one fill: a color or a brush over one rect, which composites with the layer's blend
// mode and operator (layoutBackgroundFillOf). It owns the stops of its brush, which layoutBackgroundFillReset frees.
struct LayoutBackgroundFill {
    PrRect rect;                        // where the layer paints, within its clip box but not its curve; empty for none
    PrDrawBrush brush;                  // if `brushed`; its stops are `stops`
    PrColor16 color;                    // if not `brushed`
    bool brushed;
    PrDrawBlendMode blendMode;
    PrDrawComposite composite;
    RawArray<PrDrawColorStop> stops;
};

// Sets `out` to the fill of `g` over `rect`, in a gradient box of `box`, compositing normally. `compounds` resolves the
// compound lengths that `g` names, if any.
void layoutBackgroundGradientFill(const LayoutCompounds* PR_NULLABLE compounds, const PrLayoutGradient& g, PrRect box,
    PrRect rect, LayoutBackgroundFill* out);

// Returns the paint of `fill`, which points into `fill`, with its edges as `edges` says.
PrDrawPaint layoutBackgroundFillPaint(const LayoutBackgroundFill& fill, PrDrawEdges edges);

// Sets `out` to the fill of the background layer `layer` and returns true if the layer paints as one fill, as
// layoutBackgroundPaintLayer records it: a gradient with no filter whose one tile covers what it paints. A layer that
// paints nothing is a fill with an empty rect. Returns false for any other layer.
bool layoutBackgroundFillOf(const LayoutCompounds* compounds, const PrLayoutBackgroundLayer& layer,
    const LayoutBackgroundBoxes& boxes, LayoutBackgroundFill* out);

// Frees the stops of `fill`.
void layoutBackgroundFillReset(LayoutBackgroundFill* fill);

// Gives `boxes` the corners of `border`, the border box's shape: the padding box's and the content box's corners are
// the border box's, reduced by the widths between them (css-backgrounds-3/#corner-shaping). Only the boxes in `used`, a
// mask of PrLayoutVisualBox bits, are given their shapes, since insetting a shape costs more than its use.
void layoutBackgroundRound(LayoutBackgroundBoxes& boxes, const PrCornerRect& border, uint32_t used);

// Returns the size of a tile of the background layer `layer` in a positioning area of `area`
// (css-backgrounds-3/#background-size), after round repetition fits whole copies to the area. An axis of zero or less
// draws nothing.
PrVec2 layoutBackgroundTileSize(const LayoutCompounds* compounds, const PrLayoutBackgroundLayer& layer, PrVec2 area);

// Records the background layer `layer`. It is sized and placed in the box that its origin names, and painted within the
// box that its clip names, with its blend mode and operator. An image is drawn from `textures`, and a layer whose image
// has not arrived draws nothing. Returns true if anything was recorded.
bool layoutBackgroundPaintLayer(LayoutTextures* textures, const LayoutCompounds* compounds,
    const PrLayoutBackgroundLayer& layer, const LayoutBackgroundBoxes& boxes, PrDrawRecorder* recorder);

// Returns a picture of what layoutBackgroundPaintLayer records for `layer` alone, with a reference for the caller, as a
// mask layer reads it. If a painter draws the layer's image and the tree keeps the drawing, the picture is the one that
// the tree keeps for that drawing placed in the same way, so that it keeps its id from paint to paint.
const PrDrawPicture* layoutBackgroundLayerPicture(LayoutTextures* textures, const LayoutCompounds* compounds,
    const PrLayoutBackgroundLayer& layer, const LayoutBackgroundBoxes& boxes);

// Asks the cache for a texture of `image` as `ask` describes. Returns true and writes the texture, with a reference for
// the caller, to `*out` unless the image failed or there is no cache. The texture holds the version that the ask needs,
// a smaller version while the needed one is on its way, or nothing before any has arrived, and the cache keeps it
// current. If the needed version has not arrived, the ask joins the asks that the tree waits for.
//
// If `plays` is set, an image that changes over time, such as an animated one, plays: the texture holds the picture
// that the image shows at the time of the cache, and follows the image from then on, so that a recording that draws it
// shows each picture without being recorded again.
bool layoutTextureOf(LayoutTextures* PR_NULLABLE textures, const PrTextureSource* image, PrTextureCacheAsk ask,
    bool plays, const PrTextureTimeline* PR_NULLABLE timeline, const PrTexture* PR_NULLABLE* PR_NONNULL out);

// Waits for each ask that a picture that the tree draws awaits (prDrawPictureAwaited): a painter's drawing, or a
// replaced element's picture.
void layoutTexturesAwait(LayoutTextures* textures, const PrDrawPicture* drawing);

// Takes a recorder from the textures' idle recorders, or creates one, and begins a picture.
PrDrawRecorder* layoutRecorderBegin(LayoutTextures* textures);

// Finishes the picture of a recorder that layoutRecorderBegin returned, returns the recorder to the idle recorders, and
// returns the picture with a reference for the caller.
const PrDrawPicture* layoutRecorderFinish(LayoutTextures* textures, PrDrawRecorder* recorder);

// Discards the picture of a recorder that layoutRecorderBegin returned, and returns the recorder to the idle recorders.
void layoutRecorderDiscard(LayoutTextures* textures, PrDrawRecorder* recorder);

// Returns true if the tree's recordings are stale: the cache moved to another device. Otherwise makes each waiting ask
// again, because a trim of the cache cancels a queued realization that no ask in the frame requested. An ask that has
// arrived or failed is removed from the waiting asks.
bool layoutTexturesRefresh(LayoutTextures* textures);

// Stops waiting for every ask, and records the cache's current generation as the generation that the next recordings
// draw from.
void layoutTexturesForget(LayoutTextures* textures);

// Stops waiting for every ask, drops every kept drawing of a painter, frees the recorders and the memory that they
// used. Does not read the cache.
void layoutTexturesReset(LayoutTextures* textures);

// The most paints that a kept drawing of a painter, or a kept list of a mask layer, outlasts without being drawn, and
// the most of each that a tree keeps.
constexpr uint32_t kLayoutPainterMaxIdlePaints = 64;
constexpr uint32_t kLayoutPainterMaxDrawings = 512;

// Starts the paint `paint`, and drops the drawings that the paints before it left unused for longer than
// kLayoutPainterMaxIdlePaints.
void layoutPainterDrawingsBegin(LayoutPainterDrawings* drawings, uint32_t paint);

// Drops the kept drawing at `at`, or the kept list of a mask layer at `at`. The one that was last takes its place.
void layoutPainterDrawingsErase(LayoutPainterDrawings* drawings, uint32_t at);
void layoutPainterDrawingsErasePlaced(LayoutPainterDrawings* drawings, uint32_t at);

// Drops every kept drawing and every kept list of a mask layer, keeping the storage.
void layoutPainterDrawingsClear(LayoutPainterDrawings* drawings);

// The image of a background, mask or mask border layer, or of an item of a cross-fade, is the part of a
// PrLayoutBackgroundLayer that describes what draws: its kind, rendering, orientation, natural dimensions, limit,
// filter list and what its kind draws. The functions below read that part alone, and recurse into a cross-fade's items.

// Appends the bytes that identify `image` to `key`: a gradient's stops, a filter list's items and a cross-fade's items
// in place of the pointers to them, an image's or list's address, and a painter's function and context. Equal images
// append equal bytes.
void layoutImageKey(RawArray<uint8_t>& key, const PrLayoutBackgroundLayer& image);

// Adds `delta` to the references of what `image` names: its images and lists, the contexts of its painters that share
// them, the sources of its filter lists, and the compounds of its gradients' lengths unless `compounds` is null. A list
// is frozen when it gains a reference.
void layoutImageCount(LayoutCompounds* PR_NULLABLE compounds, const PrLayoutBackgroundLayer& image, uint32_t delta);

// Points `image` at copies of the arrays that it points to, which layoutImageFree frees: its filter items, its
// gradient's stops and its cross-fade's items, with copies of theirs.
void layoutImageCopy(PrLayoutBackgroundLayer& image);
void layoutImageFree(PrLayoutBackgroundLayer& image);

// Calls `visit` with each painter that draws `image`, its own or one of an image that it cross-fades.
template <typename Visit>
void layoutImageEachPainter(const PrLayoutBackgroundLayer& image, Visit visit) {
    if (image.kind == PrLayoutImageKind_Painter) {
        visit(image.painter);
    } else if (image.kind == PrLayoutImageKind_CrossFade) {
        for (uint32_t i = 0; i < image.crossFade.itemCount; ++i)
            layoutImageEachPainter(image.crossFade.items[i].image, visit);
    }
}

// Returns the source of the image of `layer` drawn at its concrete object size `size`, in pixels, filtered by its
// filter list. The source covers the rectangle from the origin to `size`, or the image's own extent if it is unfiltered
// and is scaled to `size`. A picture that the source reads may be written to `drawn`, which the caller releases.
//
// An image is drawn from `textures`. If it has no texture, the source is not valid (prDrawSourceIsValid), and the
// caller records nothing with it. The picture that records the source holds its texture or picture.
//
// An image is asked for at the detail that `size` shows in target pixels. `sampling` receives the sampling that draws
// the source over `size`: from mip levels if the image is smooth, which the cache makes where the image is minified
// (PrTextureCacheFlag_Levels), and otherwise as the layer's rendering says. An image drawn at the size of a replaced
// element's image therefore samples as that image does.
PrDrawSource layoutImageSource(LayoutTextures* textures, const LayoutCompounds* PR_NULLABLE compounds,
    const PrLayoutBackgroundLayer& layer, PrVec2 size, const PrDrawPicture* PR_NULLABLE* PR_NONNULL drawn,
    PrDrawSampling* sampling);

// Returns true if one of `count` layers composites onto the layers below it otherwise than normally and source-over, so
// that the background is an isolated group (compositing-1/#background-blend-mode).
bool layoutBackgroundBlends(const PrLayoutBackgroundLayer* layers, uint32_t count);

// Appends the bytes that identify a source to `key`: its functions, its context and its version.
void layoutSourceKey(RawArray<uint8_t>& key, const PrLayoutSource& source);

// Adds `delta` to the references of a source's context, if the source shares it.
void layoutSourceCount(const PrLayoutSource& source, uint32_t delta);

// Appends the bytes that identify `count` filter items to `key`: every field that drawing reads, and their sources.
void layoutFilterKey(RawArray<uint8_t>& key, const PrLayoutFilter* PR_NULLABLE filters, uint32_t count);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
