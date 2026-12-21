// Pictures' internals: the layout of a picture's block, a recorder's state, and what pictures and filters share: the
// references that they hold to what they draw, and their ids.

#pragma once

#include "pr/align.h"
#include "pr/atomic.h"
#include "pr/draw.h"
#include "pr/draw_items.h"
#include "pr/draw_picture.h"
#include "pr/float.h"
#include "pr/raw_array.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct DrawKeyedIndex;

// A picture's header, at the start of the one block that holds the picture: then its items, from kDrawPictureItems up
// to `end`, then `resourceCount` references (DrawResource), from `end`, then `awaitedCount` asks that it awaits, each
// holding a reference to its source, then `reachCount` pictures that it reaches (DrawReach).
struct DrawPicture {
    mutable Atomic<uint32_t> references;    // changes behind const, as holders retain and release the picture
    uint32_t end;
    uint64_t id;
    PrDrawPictureFacts facts;
    uint32_t resourceCount;
    uint32_t capacity;                      // the bytes of the block
    uint32_t awaitedCount;                  // the asks that it awaits (PrDrawAwaited), after its references
    uint32_t depth;                         // how deep scopes and embedded pictures nest in it (prDrawPictureDepth)
    uint64_t walkItems;                     // what a walk of it visits (prDrawPictureWalkItems)
    uint64_t distinctItems;                 // the distinct items that it reaches (prDrawPictureDistinctItems)
    uint32_t reachCount;                    // zero for a picture that embeds none, which reaches itself alone

    // Its keyed index (draw_keyed.h), found the first time a reader asks, which the picture owns.
    mutable Atomic<DrawKeyedIndex*> keyed;
};

// The offset of a picture's first item, past its header.
constexpr uint32_t kDrawPictureItems = uint32_t(alignUp(sizeof(DrawPicture), 8));

// Returns the bytes of a geometry of `kind` inline in a record: the member of PrDrawGeometry's union, a polyline's
// header, whose arrays follow it, or a path's pointer.
uint32_t drawGeometryBytes(PrDrawGeometryKind kind);

// A reference that a picture or a filter holds, released by calling `release` with `context`.
struct DrawResource {
    void (*release)(void* PR_NULLABLE context);
    void* PR_NULLABLE context;
};

// A picture that another reaches through its embeds, and the items that it records itself. A picture keeps a sample of
// the pictures that it reaches, itself among them, from which the distinct items that it reaches are estimated: those
// of the kDrawReachSample pictures of the highest priority, each a picture's items over a uniform hash of its id, and
// the threshold that the next highest sets (priority sampling, Duffield, Lund and Thorup). The samples of pictures
// merge into the sample of what they reach together, as an embed merges them, each picture counted once however many
// ways reach it, so finding it costs a sample's length an embed. A picture that reaches fewer pictures than a sample
// holds keeps them all, and its count is exact.
struct DrawReach {
    uint64_t id;
    uint64_t items;
};

// The pictures that a sample holds: those it estimates from, and the one whose priority is the threshold.
constexpr uint32_t kDrawReachSample = 16;
constexpr uint32_t kDrawReachKept = kDrawReachSample + 1;

// The record of a scope that records nothing.
constexpr uint32_t kDrawNoRecord = 0xffffffffu;

// A scope that is open in a recorder.
struct DrawOpenScope {
    uint32_t record;            // the offset of its record, or kDrawNoRecord for a scope that records nothing
    uint32_t fixups;            // the counts of the recorder's arrays when it opened, which removing it restores
    uint32_t resources;
    PrDrawPictureFacts children; // of what is recorded in it so far, in its space
    uint32_t depth;              // the scopes with records open from the root to it, itself included
    bool knockout;               // a knockout layer, whose children composite against its initial state
    bool over;                   // deeper than kPrDrawMaxDepth, or inside such a scope: its pop removes it
};

// The state of a recorder (PrDrawRecorder).
struct DrawRecorder {
    // The block of the picture being recorded, which the picture takes when it is finished. Every offset in the
    // recorder is from its start.
    uint8_t* PR_NULLABLE data;
    uint32_t used;
    uint32_t capacity;
    uint32_t nextCapacity;      // the size of the last picture, which the next one starts with

    // The offsets of the pointers in the block that point into it, which move with it when it grows.
    RawArray<uint32_t> fixups;

    RawArray<DrawResource> resources;  // what the items reference, released if their scope is removed
    RawArray<PrDrawAwaited> awaited;   // each once, holding a reference to its source
    RawArray<DrawOpenScope> open;      // the root, then each open scope, innermost last

    // The offsets of the brush and the stroke copied last, or zero. An item whose brush or stroke equals one of them
    // shares the copy, so that items recorded in one paint store it once.
    uint32_t lastBrush;
    uint32_t lastStroke;
    uint32_t deepest;           // how deep what is recorded nests, as the picture's depth
    uint64_t walkItems;         // the items recorded, and those of the pictures that they embed
    uint64_t ownItems;          // the items recorded
    RawArray<DrawReach> reach;  // a sample of the pictures that the embeds reach (DrawReach)
    bool begun;
};

// Releases each of `count` references.
void drawResourcesRelease(const DrawResource* PR_NULLABLE resources, uint32_t count);

// Adds to `resources` a reference to what `source` draws from: its picture or its texture.
void drawSourceRetain(const PrDrawSource& source, RawArray<DrawResource>* resources);

// Returns a number unique to a picture or a filter for the life of the process.
uint64_t drawNextId();

// ---------------------------------------------------------------------------------------------------------------------
// Facts of scopes, by the rules that pictures and scenes share

// The regions of facts whose regions cannot be bounded, as a transform's that reaches past the floats does.
constexpr PrRect kDrawEverywhere{-kPrF32Max, -kPrF32Max, kPrF32Max, kPrF32Max};

// Adds what `facts` covers and reads to `into`.
void drawFactsMerge(PrDrawPictureFacts& into, const PrDrawPictureFacts& facts);

// Returns true if what `facts` describes may change a pixel.
bool drawFactsPaint(const PrDrawPictureFacts& facts);

// Returns true if what `facts` describes may change a pixel or holds regions, which a recording keeps.
bool drawFactsHold(const PrDrawPictureFacts& facts);

// Returns the facts of a scroll scope over children whose facts are `children`, which a play moves by minus any offset
// in `range`.
PrDrawPictureFacts drawScrollFacts(PrRect range, const PrDrawPictureFacts& children);

// Returns the facts of a scope over children whose facts are `children`, in the space around the scope. A transform
// that collapses the plane draws nothing but the pixels written inside it. A layer's bounds are used as they are
// (drawLayerTakeBounds).
PrDrawPictureFacts drawTransformFacts(const PrDrawTransform& transform, const PrDrawPictureFacts& children);
PrDrawPictureFacts drawClipFacts(const PrDrawClip& clip, const PrDrawPictureFacts& children);
PrDrawPictureFacts drawLayerFacts(const PrDrawLayer& layer, const PrDrawPictureFacts& children);

// Gives a layer without bounds the bounds of its children, unless they are unbounded or reach past them in target
// pixels, or write pixels, whose bounds are not in the layer's space, or its operator changes what lies outside them.
void drawLayerTakeBounds(PrDrawLayer& layer, const PrDrawPictureFacts& children);

// Returns the clip that a clip scope records for `clip`: a path that outlines a rectangle becomes that rectangle.
PrDrawClip drawClipNormalize(const PrDrawClip& clip);

// ---------------------------------------------------------------------------------------------------------------------
// Copying

// Opens the scope `item` in the recorder's picture, with its value, as the call that recorded it did.
void drawPushScope(PrDrawRecorder* recorder, PrDrawItem item);

// Records `item`, with its children if it is a scope, into the recorder's picture as the calls that recorded it would,
// with the values of its scopes. A play's flattening records the items that it does not change so.
void drawRecordItem(PrDrawRecorder* recorder, PrDrawItem item);

} // namespace pr_impl

// C opaque types
struct PrDrawPicture : pr_impl::DrawPicture {};
struct PrDrawRecorder : pr_impl::DrawRecorder {};

PR_ASSUME_NONNULL_END
