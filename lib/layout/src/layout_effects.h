// Effects: the shapes, masks and filter lists that a tree interns for its compositing groups, and how a box's clip
// path, mask, filters and blending apply around its content.
//
// css-masking-1 - https://drafts.fxtf.org/css-masking-1/
// css-shapes-1 - https://drafts.csswg.org/css-shapes-1/
// filter-effects-1 - https://drafts.fxtf.org/filter-effects-1/
// filter-effects-2 - https://drafts.fxtf.org/filter-effects-2/
// compositing-1 - https://drafts.fxtf.org/compositing-1/
//
// A box's effects are resolved once its box is laid out, in the space of its border box from its top left, into what
// lib/draw applies around a group: a clip, a mask, filters and a blend. What they read of the box is its boxes and its
// overflow, so a scene resolves them where it places the box's layer.

#pragma once

#include "pr/draw.h"
#include "pr/draw_filter.h"
#include "pr/draw_picture.h"
#include "pr/hash_index.h"
#include "pr/layout_style.h"
#include "pr/path.h"
#include "pr/raw_array.h"

#include "layout/src/layout_background.h"
#include "layout/src/layout_fragment.h"
#include "layout/src/layout_index.h"
#include "layout/src/layout_value.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct LayoutFragment;
struct LayoutStyles;
struct LayoutTree;

// ---------------------------------------------------------------------------------------------------------------------
// Interning

// The kinds of entry that the effect lists intern.
enum {
    LayoutEffectKind_Shape,
    LayoutEffectKind_Mask,
    LayoutEffectKind_Filter,
    LayoutEffectKind_Shadow,
    LayoutEffectKind_Count,
};
typedef uint8_t LayoutEffectKind;

// An interned shape, mask or filter list, with the storage it owns: a polygon's points and a path for a shape, the
// layers for a mask, whose images point to copies that the entry owns (layoutImageCopy), and the items for a filter
// list. `filterCount` counts a filter list's items.
struct LayoutEffectEntry {
    bool live;                      // false while the entry is free, and for the none entry at index 0
    PrLayoutShape shape;
    PrLayoutMask mask;
    PrLayoutFilter* PR_NULLABLE filters;
    uint32_t filterCount;
    PrLayoutShadow* PR_NULLABLE shadows;
    uint32_t shadowCount;
    RawArray<uint8_t> key;             // the bytes that equal values share
    uint32_t hash;
    uint32_t references;            // number of compositing groups that name it
};

// One kind's interned entries. Index 0 is none, which is never freed. An index names its entry until the entry is
// freed.
struct LayoutEffectTable {
    RawArray<LayoutEffectEntry> entries;
    RawArray<uint32_t> free;           // freed indices, which interning reuses
    HashIndex index;
    RawArray<uint32_t> candidates;     // indices whose references may have fallen to none (LayoutTable::candidates)
};

// The shapes, masks and filter lists of a tree's styles, by LayoutEffectKind.
struct LayoutEffectLists {
    LayoutEffectTable tables[LayoutEffectKind_Count];
};

// Prepares the tables with none at index 0 of each.
void layoutEffectListsInit(LayoutEffectLists* lists);

// Interns a shape, a mask or a filter list, as prLayoutShapeIntern, prLayoutMaskIntern and prLayoutFilterIntern define.
// An entry that they add holds references to the compounds that its lengths name, and to its images, lists, painters
// and sources.
PrLayoutShapeIndex layoutEffectListsInternShape(LayoutEffectLists* lists, LayoutCompounds* compounds,
    const PrLayoutShape& shape);
PrLayoutMaskIndex layoutEffectListsInternMask(LayoutEffectLists* lists, LayoutCompounds* compounds, const PrLayoutMask& mask);
PrLayoutFilterIndex layoutEffectListsInternFilter(LayoutEffectLists* lists, LayoutCompounds* compounds,
    const PrLayoutFilter* filters, uint32_t count);

// Interns a box's shadows, as prLayoutShadowIntern defines.
PrLayoutShadowIndex layoutEffectListsInternShadows(LayoutEffectLists* lists, LayoutCompounds* compounds,
    const PrLayoutShadow* shadows, uint32_t count);

// Adds `delta` to the references of the shadow list that a decoration group names.
void layoutEffectListsCountShadows(LayoutEffectLists* lists, PrLayoutShadowIndex shadows, uint32_t delta);

// Returns how far a box's outer shadows reach past its border box on any side, in pixels, or 0 for none.
float layoutShadowsReach(const LayoutEffectLists* lists, PrLayoutShadowIndex shadows);

// Returns the entry of `kind` at `index`.
inline const LayoutEffectEntry& layoutEffectAt(const LayoutEffectLists* lists, LayoutEffectKind kind, uint32_t index) {
    PR_ASSERT(index < lists->tables[kind].entries.count);
    return lists->tables[kind].entries.data[index];
}

// Adds `delta` to the references of the entries that a compositing group names, and checks in debug builds that each of
// its lengths is of a kind that its type accepts. A group that names a source holds a reference to its context.
void layoutEffectListsCount(LayoutEffectLists* lists, LayoutCompounds* compounds,
    const PrLayoutCompositingStyle& compositing, uint32_t delta);

// Frees the entries that no group names, of those listed as candidates, and releases what they hold.
void layoutEffectListsCollect(LayoutEffectLists* lists, LayoutCompounds* compounds);

// Returns true if every live entry that no group names is listed as a candidate.
bool layoutEffectListsVerify(const LayoutEffectLists* lists);

// Frees every entry and the tables' memory.
void layoutEffectListsReset(LayoutEffectLists* lists);

// ---------------------------------------------------------------------------------------------------------------------
// Questions

// Returns true if a compositing group makes a group of its box, and so a stacking context of its own: a clip path, a
// mask, a filter, a backdrop filter, a blend mode, isolation, or a backdrop root that will-change asks for. A clip
// rectangle makes none: it clips as a container (PrLayoutBoxStyle::clipped).
bool layoutCompositingGroups(const PrLayoutCompositingStyle& compositing);

// Returns true if the record `style` blends its box with what lies beneath it: a blend mode other than normal, or
// plus-lighter (compositing-1/#mix-blend-mode).
bool layoutStyleBlends(const LayoutStyles* styles, PrLayoutStyleIndex style);

// Returns true if the box of `node` is a stacking context that its style gives no layer, and its list holds a box that
// blends. Every stacking context is an isolated group (compositing-1/#csscompositingrules_CSS), so such a box takes a
// layer to isolate the box that blends. A stacking context in which nothing blends takes no layer for this.
bool layoutIsolatesBlending(const LayoutTree* tree, LayoutNodeIndex node);

// Returns true if a decoration group gives some corner of the border box a radius (PrLayoutDecorationStyle::radii).
bool layoutHasCorners(const PrLayoutDecorationStyle& decoration);

// Returns the shape of the border box `border`, with the corners of `decoration` fitted to it
// (css-backgrounds-3/#corner-overlap). A corner at a side in `broken`, a mask of PrRectSide bits at which a fragment
// breaks, is square before the others are fitted, since slicing cuts the box there (css-break-4/#break-decoration).
PrCornerRect layoutBorderShape(const LayoutStyles* styles, const PrLayoutDecorationStyle& decoration, PrRect border,
    uint8_t broken = 0);

// Returns true if the border box of `fragment` is curved, as its hit test is (layoutBorderContains), and writes its
// corners, by PrRectCorner, to `out`. `border` is the border box.
bool layoutBorderCorners(const LayoutTree* tree, const LayoutFragment* fragment, PrLayoutRect border,
    PrCorner out[PR_NONNULL PrRectCorner_Count]);

// Returns true if the container `fragment` clips its content to curves, and writes its clip's corners, by PrRectCorner,
// to `out`. `clip` is the clip that the walk gives the container: its overflow clip edge (layoutOverflowClipEdge),
// which for a scroll container lies within its padding box. The clip is curved only if it is that edge in both axes and
// no clip rectangle cuts it. Its corners follow the border's corners: inward to an edge inside the border edge
// (css-backgrounds-3/#corner-clipping), and outward to an edge past it, growing as an outer shadow's corners grow with
// its spread (css-overflow-4/#overflow-clip-margin).
bool layoutClipCorners(const LayoutTree* tree, const LayoutFragment* fragment, PrLayoutRect clip,
    PrCorner out[PR_NONNULL PrRectCorner_Count]);

// Returns true if the point `at`, in the same space as `border`, is inside the border box `border` of the box styled by
// `style`, within the curves of its corners. The corners at the sides in `broken` are square, as layoutBorderShape
// makes them.
bool layoutBorderContains(const LayoutStyles* styles, PrLayoutStyleIndex style, PrLayoutRect border, uint8_t broken,
    PrLayoutVec at);

// Returns the clip rectangle of the box of `node` whose border box is `border`, in the same space, with its auto edges
// at the border box's edges (css-masking-1/#clip-property). The box must be clipped (PrLayoutBoxStyle::clipped).
PrLayoutRect layoutClipRect(const LayoutTree* tree, LayoutNodeIndex node, PrLayoutRect border);

// Returns true if a compositing group makes its box a backdrop root (filter-effects-2/#BackdropRoot): a filter, a mask,
// a clip path, a backdrop filter or a blend mode. Isolation and a clip rectangle make none.
bool layoutCompositingIsBackdropRoot(const PrLayoutCompositingStyle& compositing);

// Appends the nodes of a filter function to `builder` (prLayoutFilterAppend).
PrDrawFilterInput layoutFilterAppend(const PrLayoutFilter& filter, PrDrawFilterInput input, PrImageEdgeMode edge,
    PrDrawFilterBuilder* builder);

// Appends the filter of `source` to `builder` (PrLayoutSourceFunctions::filter), reading `*at`, for a box whose border
// box is `box` and whose filter's object bounding box is `bounds`, and sets `*at` to its result and `*region` to its
// region. Returns false if the source hides the box.
bool layoutSourceFilterAppend(const PrLayoutSource& source, PrRect box, PrRect bounds, PrDrawFilterBuilder* builder,
    PrDrawFilterInput* at, PrRect* region);

// Returns a mask of the values of `picture` over `area`, which are zero outside it, read by `mode` in `space`.
PrDrawMask layoutMaskOf(const PrDrawPicture* picture, PrRect area, PrDrawMaskMode mode, PrColorSpace space);

// Writes to `out` the outline of `shape` in the reference box `box` as a rectangle with round or square corners, if the
// shape is one: an inset, a circle or an ellipse. The rectangle is empty if the outline encloses nothing. The shape's
// compounds are read from `compounds`, if it names any. Returns false for any other shape, whose outline is a path
// (layoutShapePath).
bool layoutShapeCornerRect(const LayoutCompounds* PR_NULLABLE compounds, const PrLayoutShape& shape, PrRect box,
    PrCornerRect* out);

// Appends the outline of `shape` in the reference box `box` to `out` (prLayoutShapePath), with its compounds read from
// `compounds`, if it names any.
void layoutShapePath(const LayoutCompounds* PR_NULLABLE compounds, const PrLayoutShape& shape, PrRect box, PrPath* out);

// ---------------------------------------------------------------------------------------------------------------------
// Transforms

// A box's transform, resolved for its reference box (css-transforms-1/#transform-box), with the perspective of its
// parent (css-transforms-2/#perspective-property).
struct LayoutResolvedTransform {
    PrMatrix4 matrix;               // relative to the origin
    PrLayoutVec origin;             // relative to the top left of the border box
    float originZ;                  // in pixels
    PrVec2 reference;               // the extent of the reference box, in pixels
    float perspective;              // the parent's distance to the eye in pixels, or 0 for none
    bool backfaceHidden;            // the box is hidden while its plane shows its back (prDMatrix4ShowsBack)

    // The parent's perspective origin, relative to the top left of the box's border box with the parent unscrolled, and
    // the parent if it is a scroll container whose offset moves the box against that origin, or kPrLayoutNodeNone.
    PrLayoutVec perspectiveOrigin;
    LayoutNodeIndex scroller;
};

// ---------------------------------------------------------------------------------------------------------------------
// Resolving a box's effects

// A box's effects, resolved in the space of its border box from its top left, as lib/draw applies them. The clips apply
// around a layer of the content, which the filter, the backdrop, the mask, the opacity and the blend apply to. The
// resolved effects hold references to their pictures, paths and filters.
struct LayoutResolvedEffects {
    bool hidden;                        // the box draws nothing, as an empty clip path asks

    // The clip rectangle of a box with a layer, used if `clipsRect` is set. It clips the filter's result
    // (css-masking-1/#placement). The box's clip as a container applies inside the group, and does not clip that
    // result.
    bool clipsRect;
    PrRect clipRect;

    // The clip path: a rectangle with round or square corners if `clipsShape` is set, or else an outline, or the
    // coverage that a source drew over `coverageArea`, or none. A shape that is such a rectangle is recorded as one, so
    // that a backend can clip to it without drawing its coverage.
    bool clipsShape;
    PrCornerRect clipShape;
    PrPath* PR_NULLABLE clipPath;
    PrPathFillRule clipRule;
    const PrDrawPicture* PR_NULLABLE coverage;
    PrRect coverageArea;

    // The mask, whose values in `maskArea` mask by `maskMode`, and which is zero outside it. Null for none.
    const PrDrawPicture* PR_NULLABLE mask;
    PrRect maskArea;
    PrDrawMaskMode maskMode;
    PrColorSpace maskSpace;

    // The filter, and whether a filter element in it places regions in the border box's space, which needs the box's
    // layer to play in a frame of its own. The region of a filter element that ends the list is the filter's region.
    const PrDrawFilter* PR_NULLABLE filter;
    bool filterSpaced;

    // The backdrop filter, whose region is the border box, and what erases the backdrop outside the border box's
    // corners at the start of the layer, as the backdrop shows only within them
    // (filter-effects-2/#backdrop-filter-operation), or null for square corners.
    const PrDrawFilter* PR_NULLABLE backdrop;
    const PrDrawPicture* PR_NULLABLE backdropErase;

    // Where the content of a layer with a backdrop filter may draw: the border box and the ink overflow. The layer's
    // bounds are then known, so that a projection of the layer is bounded even when its content draws nothing.
    PrRect backdropBounds;

    PrDrawBlendMode blendMode;
    PrDrawComposite composite;
    bool isolated;

    // The box is a backdrop root (layoutCompositingIsBackdropRoot). Its content then needs a group, which a clip path
    // alone does not push.
    bool backdropRoot;
};

// Resolves the effects of the box of `node`, whose fragment is `fragment`. For an inline box, `fragment` is its block
// container's, and the box opens on the line `opening`. The inline box's border box is the bounds of its parts there.
// The box's ink overflow, `ink`, bounds what an unclipped mask layer covers, and with the box's filter and backdrop it
// bounds the areas of the mask and of a clip that a source drew. Returns false, leaving `out` empty, if its compositing
// group is the default.
bool layoutEffectsResolve(const LayoutTree* tree, LayoutNodeIndex node, const LayoutFragment* fragment,
    LayoutPieceAt opening, PrRect ink, LayoutResolvedEffects* out);

// Releases what the resolved effects hold, and leaves them empty.
void layoutEffectsReset(LayoutResolvedEffects* effects);

// The most scopes that a box's effects open (layoutEffectsScopes).
constexpr uint32_t kLayoutEffectsMaxScopes = 3;

// A scope that a box's effects open: a clip, a layer inside it, or both, as one node of a scene applies them. The layer
// draws `content` first, if it is not null.
struct LayoutEffectScope {
    bool clips;
    PrDrawClip clip;
    bool layered;
    PrDrawLayer layer;                 // its mask, if any, is `mask`
    PrDrawMask mask;
    const PrDrawPicture* PR_NULLABLE content;
};

// Writes to `out` the scopes that the effects open, outermost first, and returns their number, with `opacity` on the
// layer of the content, which is isolated (compositing-1/#isolation). A box without an effect that needs a layer gets
// no layer unless `isolate` is set, as it is for a box in which something blends. The effects of a box that draws
// nothing open no scopes: the caller skips such a box. The scopes point into the effects, and each layer's mask into
// its scope, so `out` stays where it is while the scopes are used.
uint32_t layoutEffectsScopes(const LayoutResolvedEffects& effects, float opacity, bool isolate,
    LayoutEffectScope out[PR_NONNULL kLayoutEffectsMaxScopes]);

// Returns true if the point `at` is inside the clip path of the box of `node`, which hit testing respects
// (css-masking-1/#clipping-paths). `fragment` is the box's fragment, or for an inline box, its block container's, with
// the box's opening part on the line `opening`, and `at` is in that fragment's space. The clip path's reference box is
// the one that layoutEffectsResolve clips to. A mask does not limit where a box is hit.
bool layoutEffectsContain(const LayoutTree* tree, LayoutNodeIndex node, const LayoutFragment* fragment,
    LayoutPieceAt opening, PrVec2 at);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
