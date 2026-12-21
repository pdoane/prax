// Pictures: drawing recorded once and never changed, which any number of threads play.
//
// A recorder records one picture at a time, in paint order. Leaves draw; scopes (transforms, clips, layers and marks)
// apply to what is recorded until their pop, which closes the innermost open scope. A leaf's coordinates are in the
// space of the transforms open when it is recorded.
//
// A picture copies what each call passes, clones paths, and holds a reference to every font, filter, picture and
// texture it names. What cannot paint is not recorded: a fill with no area, a color with no alpha, a scope that holds
// nothing, a layer with no effect.
//
// Scopes and embedded pictures nest at most kPrDrawMaxDepth deep, counted from a picture's root through every picture
// that it embeds, so that whoever walks a picture, a renderer or a translator, walks a bounded depth of it whatever
// content made it. A scope opened deeper records nothing, and nothing recorded inside it either; an embed whose picture
// would nest deeper is not recorded. Likewise a walk of a picture through every picture that it embeds visits at most
// kPrDrawMaxWalkRepeat times the distinct items that it reaches, the items recorded in it and in each picture that it
// embeds counted once, or kPrDrawMaxWalkItems if that is more: however often pictures embed one another, a walk costs a
// bounded multiple of what was recorded, and content that is not repeated always draws whole. An embed that would take
// a picture past that is not recorded.
//
// A finished picture knows what it covers and what it reads (PrDrawPictureFacts), so a consumer never walks it to find
// out. Its id names its contents for the life of the process; a picture recorded again is a new picture with a new id.
//
// The planner, the executors and the translators read a picture's items in place (pr/draw_items.h).

#pragma once

#include "pr/base.h"
#include "pr/draw.h"
#include "pr/raw_string.h"
#include "pr/texture_cache.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The deepest that scopes and embedded pictures nest in a picture.
enum { kPrDrawMaxDepth = 512 };

// How many times over a walk of a picture, through every picture that it embeds, may visit the distinct items that it
// reaches, and how many items it may visit whatever it reaches.
enum { kPrDrawMaxWalkRepeat = 16 };
enum { kPrDrawMaxWalkItems = 1 << 20 };

// Records pictures, one at a time, and keeps its working storage from one picture to the next. One thread uses a
// recorder at a time.
typedef struct PrDrawRecorder PrDrawRecorder;

// Creates a recorder with no picture begun, or frees one.
PrDrawRecorder* prDrawRecorderCreate(void);
void prDrawRecorderDestroy(PrDrawRecorder* PR_NULLABLE recorder);

// Begins a picture. A picture that was begun and not finished is discarded.
void prDrawRecorderBegin(PrDrawRecorder* recorder);

// Finishes the picture and returns it with one reference. Every scope must be closed.
PrDrawPicture* prDrawRecorderFinish(PrDrawRecorder* recorder);

// Returns the number of scopes open.
uint32_t prDrawRecorderDepth(const PrDrawRecorder* recorder);

// Returns how deep scopes and embedded pictures nest in the picture, through the pictures that it embeds: zero for a
// picture of leaves alone, and at most kPrDrawMaxDepth.
uint32_t prDrawPictureDepth(const PrDrawPicture* picture);

// Returns how many items a walk of the picture visits, through every picture that it embeds.
uint64_t prDrawPictureWalkItems(const PrDrawPicture* picture);

// Returns how many distinct items the picture reaches: those recorded in it and in each picture that it embeds, through
// every picture embedded, each picture counted once. It is exact while the picture reaches few pictures, and otherwise
// an estimate from a sample of them that is within a few tens of percent.
uint64_t prDrawPictureDistinctItems(const PrDrawPicture* picture);

// ---------------------------------------------------------------------------------------------------------------------
// Leaves

// Fills or strokes a geometry, as `paint` says. A Line needs a stroke.
void prDrawShape(PrDrawRecorder* recorder, PrDrawGeometry geometry, PrDrawPaint paint);

// Draws a run of glyphs, each at its position from `origin`, filled or stroked as `paint` says. Each glyph composites
// on its own. A filled color glyph paints its own colors times the paint's alpha, and takes the paint's color where its
// font asks for the text color. The glyphs of an aliased font (prFontIsAliased) draw aliased, whatever the paint's
// edges.
void prDrawGlyphs(PrDrawRecorder* recorder, const PrFontGlyphRun* run, PrVec2 origin, PrDrawPaint paint);

// Draws a box's border, shadow or text decoration. A border's sides paint their own colors or brushes, and it reads
// only the paint's operator, blend mode and edges. A shadow and a decoration paint the paint's color or brush, and have
// no stroke.
void prDrawBorder(PrDrawRecorder* recorder, const PrDrawBorder* border, PrDrawPaint paint);
void prDrawShadow(PrDrawRecorder* recorder, const PrDrawShadow* shadow, PrDrawPaint paint);
void prDrawDecoration(PrDrawRecorder* recorder, const PrDrawDecoration* decoration, PrDrawPaint paint);

// Draws an image on its destination, times the paint's color. The paint has no brush and no stroke.
void prDrawImage(PrDrawRecorder* recorder, const PrDrawImageDraw* image, PrDrawPaint paint);

// Replaces the target's pixels with the texels of a Texture source, the top left of its rect at `origin` in target
// pixels. Transforms, clips and compositing do not apply, so a picture that writes pixels reaches every clip.
void prDrawPixels(PrDrawRecorder* recorder, PrDrawSource source, PrIVec2 origin);

// Plays a finished picture as if it were recorded here, moved by `offset` in the current space.
void prDrawEmbed(PrDrawRecorder* recorder, const PrDrawPicture* picture, PrDVec2 offset);

// Draws the play that the play drawing the picture fills `key` with (PrDrawPlay::slots), such as another document's,
// cut to `bounds` in the current space, or nothing if it fills none. `key` is not zero.
void prDrawSlot(PrDrawRecorder* recorder, uint64_t key, PrRect bounds);

// Notes a region of the producer's `key`, not zero, over `geometry` in the current space, as a reader that finds what
// lies at a point reads it (pr/draw_place.h). A region draws nothing, and renderers and writers skip it.
void prDrawRegion(PrDrawRecorder* recorder, uint64_t key, PrDrawGeometry geometry);

// ---------------------------------------------------------------------------------------------------------------------
// Images that have not arrived

// An ask of a texture cache whose answer had not arrived, or held a smaller version, when a picture that draws its
// texture was recorded (pr/texture_cache.h).
typedef struct PrDrawAwaited {
    const PrTextureSource* source;
    PrTextureCacheAsk ask;
} PrDrawAwaited;

// Notes that the picture draws the texture that `ask` for `source` answers, which has not arrived or holds a smaller
// version, and holds a reference to the source. The texture draws what arrives without the picture being recorded
// again, but a trim of the cache cancels a realization that no frame asks for, so a holder that keeps the picture asks
// again for what it awaits until it arrives (prDrawPictureAwaited). A picture awaits what the pictures it plays or
// samples await.
void prDrawAwait(PrDrawRecorder* recorder, const PrTextureSource* source, PrTextureCacheAsk ask);

// Asks `cache` for `source` as prTextureCacheRealize does, and awaits the answer if it is Pending or Partial
// (prDrawAwait). Returns the state, and writes the texture that answers the ask, with a reference for the caller.
PrTextureCacheState prDrawRealize(PrDrawRecorder* recorder, PrTextureCache* cache, const PrTextureSource* source,
    PrTextureCacheAsk ask, const PrTexture* PR_NULLABLE* PR_NONNULL out);

// ---------------------------------------------------------------------------------------------------------------------
// Scopes

// Opens a scope, which applies to what is recorded until the matching prDrawPop. A transform whose composition
// collapses the plane draws nothing inside it.
void prDrawPushTransform(PrDrawRecorder* recorder, PrDrawTransform transform);
void prDrawPushClip(PrDrawRecorder* recorder, PrDrawClip clip);
void prDrawPushLayer(PrDrawRecorder* recorder, const PrDrawLayer* layer);

// Opens a scroll scope: what is recorded until its pop moves by minus the offset that the play gives `key`, not zero
// (PrDrawValue::scroll), as a scroll container's content moves, or stays where it is if the play gives none. The play
// gives an offset within `range`, an area of offsets that may be infinite, so that the scope's facts hold its content
// at every offset that it may take.
void prDrawPushScroll(PrDrawRecorder* recorder, uint64_t key, PrRect range);

// Opens a mark, which labels what is recorded until its pop with the producer's `key`, not zero, such as the node of a
// document. A mark changes nothing that draws; a writer joins marks to a semantic tree (pr/semantic.h).
void prDrawPushMark(PrDrawRecorder* recorder, uint64_t key);

// Closes the innermost open scope.
void prDrawPop(PrDrawRecorder* recorder);

// ---------------------------------------------------------------------------------------------------------------------
// Pictures

// Adds or releases a reference. The last release frees the picture.
void prDrawPictureRetain(const PrDrawPicture* picture);
void prDrawPictureRelease(const PrDrawPicture* PR_NULLABLE picture);

// Returns the picture's id, unique to its contents for the life of the process.
uint64_t prDrawPictureId(const PrDrawPicture* picture);

// What a picture covers and what it reads, computed as it was recorded.
enum {
    PrDrawPictureFlag_WritesPixels = 1 << 0,       // it, or a picture it plays, writes pixels (prDrawPixels)
    PrDrawPictureFlag_ReadsBackdrop = 1 << 1,      // a layer in it reads what lies beneath, outside any backdrop root
    PrDrawPictureFlag_ReadsDestination = 1 << 2,   // a draw or a layer reads the destination on some surface
                                                   // (prDrawCompositeReadsDestination), or is knockout or linear
    PrDrawPictureFlag_Marks = 1 << 3,              // it holds marks

    // A draw or a layer adds to what lies beneath it (prDrawCompositeAdds), outside any isolated layer: what it draws
    // depends on what lies beneath it, as a draw's that reads the destination does, though it may read nothing.
    PrDrawPictureFlag_Adds = 1 << 4,

    // It holds scroll scopes or keyed layers, whose values a play gives (PrDrawValue).
    PrDrawPictureFlag_Keyed = 1 << 5,

    // It holds slots (prDrawSlot), which draw within their bounds what the play fills them with, which may read and add
    // to what lies beneath as the flags of the fill's picture say.
    PrDrawPictureFlag_Slots = 1 << 6,

    PrDrawPictureFlag_Regions = 1 << 7,             // it holds regions (prDrawRegion), which its bounds leave out

    // It holds keyed layers, which a play that gives them a transform or a projection draws outside the facts that they
    // were recorded with, and the facts of the scopes around them. A play's facts say where it draws (prDrawPlayFacts).
    PrDrawPictureFlag_KeyedLayers = 1 << 8,

    // A paint, a mask or a clip in it lies in the target's pixels (PrDrawBrushSpace_Target, PrDrawClip::target), which
    // stay where they are wherever what it draws moves.
    PrDrawPictureFlag_Pinned = 1 << 9,
};
typedef uint16_t PrDrawPictureFlags;

// What a picture covers and reads.
//
// The area that the picture may cover is `bounds`, in its own space, widened by `reach` in target pixels. It holds the
// exact geometry of what paints, so a consumer that maps it to target pixels rounds it out and widens it by a pixel for
// antialiased and snapped edges. A draw covers its shape, whatever its operator; a layer whose operator is unbounded
// covers its bounds. The area that its regions and slots take is `regions`, which a consumer that finds what lies at a
// point, as a hit test does, skips a picture by where the point misses it. Neither holds where a play moves keyed
// layers (PrDrawPictureFlag_KeyedLayers).
typedef struct PrDrawPictureFacts {
    PrRect bounds;                  // empty if the picture paints nothing in its own space
    PrRect regions;                 // empty if the picture holds no region and no slot
    float reach;                    // how far past `bounds` a non-scaling shadow reaches, in target pixels
    bool unbounded;                 // it may cover anything: written pixels, or a layer whose result area is not known
    PrDrawPictureFlags flags;
} PrDrawPictureFacts;

// Returns the picture's facts.
PrDrawPictureFacts prDrawPictureFacts(const PrDrawPicture* picture);

// Returns true if nothing the picture draws, played under `transform`, reaches `clip`, a rectangle of target pixels.
bool prDrawPictureMisses(const PrDrawPicture* picture, PrAffine2 transform, PrRect clip);

// Return the number of asks that the picture awaits, and the ask at `index` (prDrawAwait).
uint32_t prDrawPictureAwaitedCount(const PrDrawPicture* picture);
PrDrawAwaited prDrawPictureAwaited(const PrDrawPicture* picture, uint32_t index);

// Returns the bytes the picture holds, not counting the resources it references.
size_t prDrawPictureBytes(const PrDrawPicture* picture);

// Returns the picture as text, one leaf or scope per line, scopes' contents indented, for tests and diagnostics. A
// picture that it plays follows the leaf that plays it, one level deeper.
PrRawString prDrawPictureDump(const PrDrawPicture* picture);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
