// Draw lists: drawing recorded once and never changed again, which any number of threads then play.
//
// A list is recorded, then frozen, as a command buffer is: it is recorded in paint order by one thread, and once frozen
// (prDrawListFreeze) it never changes, and any number of holders on any thread retain it, embed it, play it and read
// it. Leaves draw; scopes (transforms, clips, layers and marks) apply to what is recorded until their pop, which closes
// the innermost open scope. A leaf's coordinates are in the space of the transforms open when it is recorded.
//
// A list copies what each call passes, clones paths, and holds a reference to every font, filter, list and texture it
// names. What cannot paint is not recorded: a fill with no area, a color with no alpha, a scope that holds nothing, a
// layer with no effect.
//
// Scopes and embedded lists nest at most kPrDrawMaxDepth deep, counted from a list's root through every list that it
// embeds, so that whoever walks a list, a renderer or a translator, walks a bounded depth of it whatever content made
// it. A scope opened deeper records nothing, and nothing recorded inside it either; an embed whose list would nest
// deeper is not recorded. Likewise a walk of a list through every list that it embeds visits at most
// kPrDrawMaxWalkRepeat times the distinct items that it reaches, the items recorded in it and in each list that it
// embeds counted once, or kPrDrawMaxWalkItems if that is more: however often lists embed one another, a walk costs a
// bounded multiple of what was recorded, and content that is not repeated always draws whole. An embed that would take
// a list past that is not recorded.
//
// A frozen list knows what it covers and what it reads (PrDrawListFacts), so a consumer never walks it to find out. Its
// id names its contents for the life of the process; a list recorded again is a new list with a new id.
//
// The planner, the executors and the translators read a list's items in place (pr/draw_items.h).

#pragma once

#include "pr/base.h"
#include "pr/draw.h"
#include "pr/raw_string.h"
#include "pr/texture_cache.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The deepest that scopes and embedded lists nest in a list.
enum { kPrDrawMaxDepth = 512 };

// How many times over a walk of a list, through every list that it embeds, may visit the distinct items that it
// reaches, and how many items it may visit whatever it reaches.
enum { kPrDrawMaxWalkRepeat = 16 };
enum { kPrDrawMaxWalkItems = 1 << 20 };

// A list of drawing, recorded and then frozen (above).
typedef struct PrDrawList PrDrawList;

// Creates an empty list to record, with one reference. Releasing it before it is frozen discards what it recorded.
PrDrawList* prDrawListCreate(void);

// Freezes a list that is being recorded, and returns it. Every scope must be closed. A list is read, retained by
// another holder, embedded and played only once frozen, and nothing records into it after. A frozen list keeps only the
// storage of what it holds.
const PrDrawList* prDrawListFreeze(PrDrawList* list);

// Returns the number of scopes open in a list that is being recorded.
uint32_t prDrawListOpenScopes(const PrDrawList* list);

// Returns how deep scopes and embedded lists nest in the list, through the lists that it embeds: zero for a list of
// leaves alone, and at most kPrDrawMaxDepth.
uint32_t prDrawListDepth(const PrDrawList* list);

// Returns how many items a walk of the list visits, through every list that it embeds.
uint64_t prDrawListWalkItems(const PrDrawList* list);

// Returns how many distinct items the list reaches: those recorded in it and in each list that it embeds, through every
// list embedded, each list counted once. It is exact while the list reaches few lists, and otherwise an estimate from a
// sample of them that is within a few tens of percent.
uint64_t prDrawListDistinctItems(const PrDrawList* list);

// ---------------------------------------------------------------------------------------------------------------------
// Leaves

// Fills or strokes a geometry, as `paint` says. A Line needs a stroke.
void prDrawShape(PrDrawList* list, PrDrawGeometry geometry, PrDrawPaint paint);

// Draws a run of glyphs, each at its position from `origin`, filled or stroked as `paint` says. Each glyph composites
// on its own. A filled color glyph paints its own colors times the paint's alpha, and takes the paint's color where its
// font asks for the text color. The glyphs of an aliased font (prFontIsAliased) draw aliased, whatever the paint's
// edges.
void prDrawGlyphs(PrDrawList* list, const PrFontGlyphRun* run, PrVec2 origin, PrDrawPaint paint);

// Draws a box's border, shadow or text decoration. A border's sides paint their own colors or brushes, and it reads
// only the paint's operator, blend mode and edges. A shadow and a decoration paint the paint's color or brush, and have
// no stroke.
void prDrawBorder(PrDrawList* list, const PrDrawBorder* border, PrDrawPaint paint);
void prDrawShadow(PrDrawList* list, const PrDrawShadow* shadow, PrDrawPaint paint);
void prDrawDecoration(PrDrawList* list, const PrDrawDecoration* decoration, PrDrawPaint paint);

// Draws an image on its destination, times the paint's color. The paint has no brush and no stroke.
void prDrawImage(PrDrawList* list, const PrDrawImageDraw* image, PrDrawPaint paint);

// Replaces the target's pixels with the texels of a Texture source, the top left of its rect at `origin` in target
// pixels. Transforms, clips and compositing do not apply, so a list that writes pixels reaches every clip.
void prDrawPixels(PrDrawList* list, PrDrawSource source, PrIVec2 origin);

// Plays a frozen list, `embedded`, as if it were recorded here, moved by `offset` in the current space.
void prDrawEmbed(PrDrawList* list, const PrDrawList* embedded, PrDVec2 offset);

// Draws the play that the play drawing the list fills `key` with (PrDrawPlay::slots), such as another document's, cut
// to `bounds` in the current space, or nothing if it fills none. `key` is not zero.
void prDrawSlot(PrDrawList* list, uint64_t key, PrRect bounds);

// Notes a region of the producer's `key`, not zero, over `geometry` in the current space, as a reader that finds what
// lies at a point reads it (pr/draw_place.h). A region draws nothing, and renderers and writers skip it.
void prDrawRegion(PrDrawList* list, uint64_t key, PrDrawGeometry geometry);

// ---------------------------------------------------------------------------------------------------------------------
// Images that have not arrived

// An ask of a texture cache whose answer had not arrived, or held a smaller version, when a list that draws its texture
// was recorded (pr/texture_cache.h).
typedef struct PrDrawAwaited {
    const PrTextureSource* source;
    PrTextureCacheAsk ask;
} PrDrawAwaited;

// Notes that the list draws the texture that `ask` for `source` answers, which has not arrived or holds a smaller
// version, and holds a reference to the source. The texture draws what arrives without the list being recorded again,
// but a trim of the cache cancels a realization that no frame asks for, so a holder that keeps the list asks again for
// what it awaits until it arrives (prDrawListAwaited). A list awaits what the lists it plays or samples await.
void prDrawAwait(PrDrawList* list, const PrTextureSource* source, PrTextureCacheAsk ask);

// Asks `cache` for `source` as prTextureCacheRealize does, and awaits the answer if it is Pending or Partial
// (prDrawAwait). Returns the state, and writes the texture that answers the ask, with a reference for the caller.
PrTextureCacheState prDrawRealize(PrDrawList* list, PrTextureCache* cache, const PrTextureSource* source,
    PrTextureCacheAsk ask, const PrTexture* PR_NULLABLE* PR_NONNULL out);

// ---------------------------------------------------------------------------------------------------------------------
// Scopes

// Opens a scope, which applies to what is recorded until the matching prDrawPop. A transform whose composition
// collapses the plane draws nothing inside it.
void prDrawPushTransform(PrDrawList* list, PrDrawTransform transform);
void prDrawPushClip(PrDrawList* list, PrDrawClip clip);
void prDrawPushLayer(PrDrawList* list, const PrDrawLayer* layer);

// Opens a scroll scope: what is recorded until its pop moves by minus the offset that the play gives `key`, not zero
// (PrDrawValue::scroll), as a scroll container's content moves, or stays where it is if the play gives none. The play
// gives an offset within `range`, an area of offsets that may be infinite, so that the scope's facts hold its content
// at every offset that it may take.
void prDrawPushScroll(PrDrawList* list, uint64_t key, PrRect range);

// Opens a mark, which labels what is recorded until its pop with the producer's `key`, not zero, such as the node of a
// document. A mark changes nothing that draws; a writer joins marks to a semantic tree (pr/semantic.h).
void prDrawPushMark(PrDrawList* list, uint64_t key);

// Closes the innermost open scope.
void prDrawPop(PrDrawList* list);

// ---------------------------------------------------------------------------------------------------------------------
// Frozen lists

// Adds or releases a reference. The last release frees the list, which may be one that is being recorded, which
// discards what was recorded in it. Only a frozen list is retained.
void prDrawListRetain(const PrDrawList* list);
void prDrawListRelease(const PrDrawList* PR_NULLABLE list);

// Returns the list's id, unique to its contents for the life of the process.
uint64_t prDrawListId(const PrDrawList* list);

// What a list covers and what it reads, computed as it was recorded.
enum {
    PrDrawListFlag_WritesPixels = 1 << 0,       // it, or a list it plays, writes pixels (prDrawPixels)
    PrDrawListFlag_ReadsBackdrop = 1 << 1,      // a layer in it reads what lies beneath, outside any backdrop root
    PrDrawListFlag_ReadsDestination = 1 << 2,   // a draw or a layer reads the destination on some surface
                                                // (prDrawCompositeReadsDestination), or is knockout or linear
    PrDrawListFlag_Marks = 1 << 3,              // it holds marks

    // A draw or a layer adds to what lies beneath it (prDrawCompositeAdds), outside any isolated layer: what it draws
    // depends on what lies beneath it, as a draw's that reads the destination does, though it may read nothing.
    PrDrawListFlag_Adds = 1 << 4,

    // It holds scroll scopes or keyed layers, whose values a play gives (PrDrawValue).
    PrDrawListFlag_Keyed = 1 << 5,

    // It holds slots (prDrawSlot), which draw within their bounds what the play fills them with, which may read and add
    // to what lies beneath as the flags of the fill's list say.
    PrDrawListFlag_Slots = 1 << 6,

    PrDrawListFlag_Regions = 1 << 7,             // it holds regions (prDrawRegion), which its bounds leave out

    // It holds keyed layers, which a play that gives them a transform or a projection draws outside the facts that they
    // were recorded with, and the facts of the scopes around them. A play's facts say where it draws (prDrawPlayFacts).
    PrDrawListFlag_KeyedLayers = 1 << 8,

    // A paint, a mask or a clip in it lies in the target's pixels (PrDrawBrushSpace_Target, PrDrawClip::target), which
    // stay where they are wherever what it draws moves.
    PrDrawListFlag_Pinned = 1 << 9,
};
typedef uint16_t PrDrawListFlags;

// What a list covers and reads.
//
// The area that the list may cover is `bounds`, in its own space, widened by `reach` in target pixels. It holds the
// exact geometry of what paints, so a consumer that maps it to target pixels rounds it out and widens it by a pixel for
// antialiased and snapped edges. A draw covers its shape, whatever its operator; a layer whose operator is unbounded
// covers its bounds. The area that its regions and slots take is `regions`, which a consumer that finds what lies at a
// point, as a hit test does, skips a list by where the point misses it. Neither holds where a play moves keyed layers
// (PrDrawListFlag_KeyedLayers).
typedef struct PrDrawListFacts {
    PrRect bounds;                  // empty if the list paints nothing in its own space
    PrRect regions;                 // empty if the list holds no region and no slot
    float reach;                    // how far past `bounds` a non-scaling shadow reaches, in target pixels
    bool unbounded;                 // it may cover anything: written pixels, or a layer whose result area is not known
    PrDrawListFlags flags;
} PrDrawListFacts;

// Returns the list's facts.
PrDrawListFacts prDrawListFacts(const PrDrawList* list);

// Returns true if nothing the list draws, played under `transform`, reaches `clip`, a rectangle of target pixels.
bool prDrawListMisses(const PrDrawList* list, PrAffine2 transform, PrRect clip);

// Return the number of asks that the list awaits, and the ask at `index` (prDrawAwait).
uint32_t prDrawListAwaitedCount(const PrDrawList* list);
PrDrawAwaited prDrawListAwaited(const PrDrawList* list, uint32_t index);

// Returns the bytes the list holds, not counting the resources it references.
size_t prDrawListBytes(const PrDrawList* list);

// Returns the list as text, one leaf or scope per line, scopes' contents indented, for tests and diagnostics. A list
// that it plays follows the leaf that plays it, one level deeper.
PrRawString prDrawListDump(const PrDrawList* list);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
