// Draw lists: recorded commands that a backend renders.
//
// A command that cannot paint is not recorded, such as a fill of a shape with no area or a command whose color has no
// alpha. A command's coordinates are in the transform space in effect when it is recorded. Transforms, clips, groups
// and marks are pushed and popped in one nesting order. Each pop closes the most recent open push, which must be of the
// same kind.
//
// A list copies the data that a call passes into storage that it owns, which stays valid until the list changes. It
// records a path as a clone, and holds a reference to each image, font, list and filter that it names. A list that
// another list references, by an embed or as a source, is frozen and must not change again.

#pragma once

#include "pr/base.h"
#include "pr/color.h"
#include "pr/draw.h"
#include "pr/geom.h"
#include "pr/path.h"
#include "pr/path_polyline.h"
#include "pr/texture_cache.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates an empty list with one reference.
PrDrawList* prDrawListCreate(void);

// Adds or releases a reference. The last release frees the list.
void prDrawListRetain(PrDrawList* list);
void prDrawListRelease(PrDrawList* PR_NULLABLE list);

// Holds a resource of the host's that the list's commands draw, such as the texture of a Texture source, until the list
// is emptied or freed, which calls `release` with `context` on the thread that does it. The list must not be frozen.
void prDrawListHold(PrDrawList* list, void (*PR_NONNULL release)(void* PR_NULLABLE context), void* PR_NULLABLE context);

// An ask of a texture cache that a list's drawing lacks or approximates: the list leaves out the source's texture or
// draws a smaller version of it, because the texture had not arrived when the list was recorded.
typedef struct PrDrawAwaited {
    const PrTextureSource* source;
    PrTextureCacheAsk ask;
} PrDrawAwaited;

// Notes that the list's drawing of `source` lacks the texture that `ask` names, or approximates it, and holds a
// reference to the source until the list is emptied or freed. A producer that asks a cache as it records calls this for
// each ask that is not Ready, so that the list's holder learns that a later recording draws more. A list that embeds
// this one, or names it as a source, awaits what this one does. The list must not be frozen.
void prDrawListAwait(PrDrawList* list, const PrTextureSource* source, PrTextureCacheAsk ask);

// Return the number of asks that the list's drawing awaits, and the ask at `index`. A holder that keeps the list asks
// for them again in each frame, so that a trim does not cancel their realizations, and records the list again when the
// cache reports an arrival.
uint32_t prDrawListAwaitedCount(const PrDrawList* list);
PrDrawAwaited prDrawListAwaited(const PrDrawList* list, uint32_t index);

// Asks `cache` for `source` as prTextureCacheRealize does, and notes the answer in the list: the list awaits a Pending
// or Partial ask (prDrawListAwait). Returns the state, and writes the texture that answers the ask, with a reference
// for the caller. The list must not be frozen.
PrTextureCacheState prDrawListRealize(PrDrawList* list, PrTextureCache* cache, const PrTextureSource* source,
    PrTextureCacheAsk ask, const PrTexture* PR_NULLABLE* PR_NONNULL out);

// Empties the list and keeps the storage. The list must not be frozen.
void prDrawListClear(PrDrawList* list);

// Clears the target to `color`, straight alpha, within `rect` and the clip. Canvas 2D's clearRect is the case of a
// transparent color. Records a clip to `rect` around a Clear command.
void prDrawListClearRect(PrDrawList* list, PrRect rect, PrColor16 color);

// Whether a contour returns to its first point. A stroke joins the ends of a closed contour and caps those of an open
// one. A fill closes every contour.
enum {
    PrDrawContour_Open,
    PrDrawContour_Closed,
};
typedef uint8_t PrDrawContour;

// Records a shape, filled or stroked as `paint` says, in its color or its brush. A line has no fill and needs a stroke.
// An image brush whose source is `list` itself paints nothing. prDrawListPolylineContour records a polyline of one
// contour.
void prDrawListRect(PrDrawList* list, PrRect rect, PrDrawPaint paint);
void prDrawListCornerRect(PrDrawList* list, PrCornerRect shape, PrDrawPaint paint);
void prDrawListEllipse(PrDrawList* list, PrVec2 center, PrVec2 radii, float rotation, PrDrawPaint paint);
void prDrawListSector(PrDrawList* list, PrVec2 center, float innerRadius, float outerRadius, float startAngle,
    float sweep, PrDrawPaint paint);
void prDrawListCapsule(PrDrawList* list, PrVec2 start, PrVec2 end, float radius, PrDrawPaint paint);
void prDrawListLine(PrDrawList* list, PrVec2 start, PrVec2 end, PrDrawPaint paint);
void prDrawListPolyline(PrDrawList* list, const PrPathPolyline* polyline, PrPathFillRule rule, PrDrawPaint paint);
void prDrawListPolylineContour(PrDrawList* list, const PrVec2* points, uint32_t pointCount, PrDrawContour contour,
    PrPathFillRule rule, PrDrawPaint paint);
void prDrawListPath(PrDrawList* list, const PrPath* path, PrPathFillRule rule, PrDrawPaint paint);

// Records a box's border. Each side paints its own color or brush, and the border reads only the paint's operator,
// blend mode and edges.
void prDrawListBorder(PrDrawList* list, const PrDrawBorder* border, PrDrawPaint paint);

// Records a box's shadow or decoration, in the paint's color or brush. The paint has no stroke.
void prDrawListDropShadow(PrDrawList* list, const PrDrawShadow* shadow, PrDrawPaint paint);
void prDrawListInnerShadow(PrDrawList* list, const PrDrawShadow* shadow, PrDrawPaint paint);
void prDrawListDecoration(PrDrawList* list, const PrDrawDecoration* decoration, PrDrawPaint paint);

// Records a nine-slice, whose regions of `source` paint as one shape, times the paint's color. The paint has no brush
// and no stroke. Nothing is recorded if `source` is `list` itself.
void prDrawListNineSlice(PrDrawList* list, PrDrawSource source, const PrDrawNineSlice* slices, PrRect destination,
    PrDrawSampling sampling, PrDrawPaint paint);

// Records a command that replaces the target's pixels with the texels of `source`, which is a Texture source. The top
// left of the source's rect goes to the target point `origin`. Transforms, clips and compositing do not apply. Nothing
// is recorded for a source that is not valid (prDrawSourceIsValid), such as one whose texels are not ready.
void prDrawListWritePixels(PrDrawList* list, PrDrawSource source, PrIVec2 origin);

// Records a run of glyphs, each placed at its position from `origin`, filled or stroked as `paint` says. Each glyph
// composites on its own. A filled color glyph paints its own colors, times the paint's alpha: its color's alpha, or its
// brush's opacity. If the font asks for the text color, the glyph uses the paint's color. The glyphs of an aliased font
// (prFontIsAliased) are recorded aliased, whatever the paint's edges.
void prDrawListGlyphs(PrDrawList* list, const PrFontGlyphRun* run, PrVec2 origin, PrDrawPaint paint);

// Plays the commands of `embedded` as if recorded here, in the current transform space moved by `offset`, and freezes
// `embedded`. The offset is in doubles, as transforms compose. Nothing is recorded if `embedded` is `list`, has open
// pushes or has no commands.
void prDrawListEmbed(PrDrawList* list, PrDrawList* embedded, PrDVec2 offset);

// Freezes the list: it must not change again. A frozen list may be embedded and read on several threads at once.
void prDrawListFreeze(PrDrawList* list);

// Pushes a transform, which applies before the current one until its pop. If the composed transform collapses the
// plane, nothing draws until its pop (prDrawTransformPush). A transform is held in doubles, and transforms compose in
// doubles. A transform in floats is widened to doubles. A projection is a group's (PrDrawGroup::projection).
void prDrawListPushTransformAffine2(PrDrawList* list, PrAffine2 transform);
void prDrawListPushTransformDAffine2(PrDrawList* list, PrDAffine2 transform);
void prDrawListPopTransform(PrDrawList* list);

// Pushes a transform that takes part in snapping as `flags` say: its origin rounded to a target pixel along the axes
// they name, or snapping inside it apart from it, or the rectangle from its origin to `extent` fitted to rounded edges
// (PrDrawSnapFlags). It pops with prDrawListPopTransform.
void prDrawListPushTransformSnapped(PrDrawList* list, PrDAffine2 transform, PrDrawSnapFlags flags);
void prDrawListPushTransformSnappedRect(PrDrawList* list, PrDAffine2 transform, PrVec2 extent);

// Pushes a clip, which applies until its pop. `targetRect` is in the target's pixels, regardless of the transforms. A
// path that outlines a rectangle with round or square corners (prPathToCornerRect) is recorded as a clip to that
// rectangle, which a backend can evaluate without drawing the path's coverage.
void prDrawListPushClipRect(PrDrawList* list, PrRect rect, PrDrawEdges edges);
void prDrawListPushClipTargetRect(PrDrawList* list, PrRect targetRect, PrDrawEdges edges);
void prDrawListPushClipCornerRect(PrDrawList* list, PrCornerRect shape, PrDrawEdges edges);
void prDrawListPushClipPath(PrDrawList* list, const PrPath* path, PrPathFillRule rule, PrDrawEdges edges);
void prDrawListPopClip(PrDrawList* list);

// Pushes a group (PrDrawGroup), which applies until its pop. A group that composites in sRGB-linear is recorded as up
// to two groups that composite in sRGB, whose filter reads what lies beneath, and its pop closes both. The pop gives a
// group without bounds the bounds of its contents (prDrawCommandsBounds), whatever its effects, unless the contents'
// bounds are unbounded or the contents write pixels.
void prDrawListPushGroup(PrDrawList* list, const PrDrawGroup* group);
void prDrawListPopGroup(PrDrawList* list);

// Pushes a mark, which labels the commands until its pop with the producer's `key`, such as the node of a document that
// the commands present, or pops it. A mark changes nothing that a list draws. It carries the meaning of the content to
// a writer, which joins its marks to a structure (pr/draw_structure.h). A key may label many marks, and is not zero.
void prDrawListPushMark(PrDrawList* list, uint64_t key);
void prDrawListPopMark(PrDrawList* list);

// Returns the number of open pushes. A list renders only if there are none.
uint32_t prDrawListDepth(const PrDrawList* list);

// Returns the area that the list may cover, in its own space, or an empty rect if the list paints nothing. A group
// whose operator is unbounded (prDrawCompositeIsUnbounded) covers its bounds. A projected group covers its bounds,
// projected and cut behind the eye (prDrawProjectionBounds). A painting command whose operator is unbounded covers its
// clip. Written pixels (prDrawListWritePixels) cover their position in the target's space, unless they are inside a
// projected group. A list that plays a list that writes pixels is unbounded.
PrRect prDrawListBounds(const PrDrawList* list);

// Returns true if nothing that the list draws, played under `transform`, reaches `clip`, a rectangle in target pixels.
// A list that writes pixels reaches every clip. A consumer of a list skips an embedded list that misses the clip in
// effect. The list caches its bounds when it is frozen, so what lies outside the clip costs only this test.
bool prDrawListMisses(const PrDrawList* list, PrAffine2 transform, PrRect clip);

// Returns the area that `count` commands may cover, in their own space, as prDrawListBounds measures a list of them.
// The commands may belong to any list, and close every scope that they open.
PrRect prDrawCommandsBounds(const PrDrawCommand* PR_NULLABLE commands, uint32_t count);

// Returns true if a group in the list, or in a list that it plays, reads what lies beneath it. Such a group has a
// backdrop, or a filter that reads the backdrop. A projected group is not a backdrop root, so a group inside it counts.
bool prDrawListReadsBackdrop(const PrDrawList* list);

// Returns true if the list, or a list that it plays, composites with what it draws over, played under `transform`: a
// command or a group with an operator other than source-over or a blend mode other than normal, a knockout group, or a
// Clear of a color that is not opaque within a clip that covers pixels in part, whose edges mix the color with what
// lies under them. A clip lets through whole pixels if each clip in force is a rectangle, under a transform that keeps
// it axis-aligned, whose edges lie on pixels or are aliased, and it lies outside any group that draws in a space of its
// own (one with a projection, a filter or a backdrop). A renderer that cannot read its target draws such a list into a
// layer of its own.
bool prDrawListReadsDestination(const PrDrawList* list, const PrDrawTransform* transform);

// How a renderer draws a group's contents (prDrawGroupDrawing). Each way renders what the group's layer would.
enum {
    PrDrawGroupDrawing_Direct,      // straight onto what lies beneath, as a group without an effect does
    PrDrawGroupDrawing_Faded,       // straight onto what lies beneath, with colors scaled by the group's opacity
    PrDrawGroupDrawing_Layer,       // into a layer, which composites with the group's effects at the pop
};
typedef uint8_t PrDrawGroupDrawing;

// The state of the surface that a group draws onto, which decides with the group how its contents draw
// (prDrawGroupDrawing).
typedef struct PrDrawGroupSurface {
    bool knockout;              // the surface belongs to a knockout group

    // True if the clips in force cover some pixel of the box that the group's layer would cover in part. For clips that
    // are rectangles, prDrawClipRectCoversInPart answers it.
    bool clippedInPart;
} PrDrawGroupSurface;

// Returns how the group that `push`, a PushGroup, opens draws its contents onto `surface`. The `count` commands from
// `push` hold the group's contents and its pop. A group with no effect (prDrawGroupHasEffect) draws Direct. Any other
// group draws into a layer on a surface that belongs to a knockout group, where the group's layer is one child that
// composites against the surface's initial state. A group whose only effect is isolation draws Direct if nothing in it
// reads what lies beneath it and the clips cover none of its pixels in part: a layer meets the clips' coverage once,
// and contents that overlap would meet it once each. A reader is a command or a group that composites other than
// source-over and normal, a knockout group, a group in another color space, a Clear that is not opaque, or written
// pixels, in the group or in a list that it plays. A backdrop is no reader: the group is no backdrop root, so a
// backdrop inside reads what lies beneath it in either way (prDrawGroupIsBackdropRoot). A group whose only effects are
// opacity and isolation draws Faded if it holds one painting command, among pushes and pops of transforms, clips and
// marks: a fill of a Rect, a CornerRect or an Ellipse, with any brush, that composites source-over and normal. Such a
// command's coverage does not overlap itself, so its color scaled by the opacity renders what the layer would, and it
// meets the clips' coverage once. Any other group draws into a layer.
PrDrawGroupDrawing prDrawGroupDrawing(const PrDrawCommand* push, uint32_t count, PrDrawGroupSurface surface);

// Returns true if a rectangle clip of `rect`, in target pixels, with antialiased edges, covers some pixel of `box` in
// part: a pixel of the box that an edge of the rectangle cuts. A rectangle whose edges lie on pixels covers none.
bool prDrawClipRectCoversInPart(PrRect rect, PrIRect box);

// Returns true if the result of the group lies within an area of the space where it is pushed, and writes the area. A
// renderer sizes the group's layer to the area, within the clip, and to the clip if this returns false. The result of a
// group without a filter or a backdrop is its contents, within its bounds. A filter that keeps transparency
// (prDrawFilterKeepsTransparency) spreads the contents' bounds by how far it reads (prDrawFilterOutset, mirrored),
// within its region (prDrawFilterRegion); one that does not draws over its region. A backdrop adds its filter's region,
// widened by how far the filter reads, which the layer holds of what lies beneath. Returns false for unknown bounds,
// for a filter or backdrop that draws without contents and has no region, and for an unbounded operator, which changes
// what lies anywhere within the clip.
bool prDrawGroupResultArea(const PrDrawGroup* group, PrRect* area);

// Returns true if the list, or a list that it plays, writes pixels (prDrawListWritePixels) outside a projected group.
// Written pixels land in the target's space wherever the list plays.
bool prDrawListWritesPixels(const PrDrawList* list);

// Returns true if the list is frozen and settled: what it draws depends on nothing but its commands and the textures
// that it samples, and it is not about to be replaced, so a renderer may keep its rendering from one frame to the next
// while the list's revision holds (prDrawListRevision). A list is not settled if it awaits an ask
// (prDrawListAwaitedCount) or holds a group that draws into the host's texture (PrDrawGroup::layer), or if a list that
// it plays, by an embed, as a source or as a mask, or a filter that it applies (prDrawFilterIsSettled) is not settled.
// The list computes the answer when it is frozen.
bool prDrawListIsSettled(const PrDrawList* list);

// Returns a count of the changes to the textures that the list samples (PrTexture), directly or through a list that it
// plays or a filter that it applies. It changes whenever any of them does, so a renderer that keeps a rendering of the
// list records it, and renders the list again once it differs.
uint64_t prDrawListRevision(const PrDrawList* list);

// Returns a number that is unique to the list's current contents for the life of the process. It is a key for data
// derived from what the list draws. It changes whenever the list changes.
uint64_t prDrawListId(const PrDrawList* list);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
