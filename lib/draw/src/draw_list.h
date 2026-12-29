// Lists' internals: the layout of a list's block, a list's state, and what lists and filters share: the references that
// they hold to what they draw, and their ids.

#pragma once

#include "pr/align.h"
#include "pr/atomic.h"
#include "pr/draw.h"
#include "pr/draw_items.h"
#include "pr/draw_list.h"
#include "pr/float.h"
#include "pr/raw_array.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct DrawKeyedIndex;
struct DrawRecording;

// A list: what it holds while it is recorded, and once frozen, its block, which holds its items, from its start up to
// `end`, then `resourceCount` references (DrawResource), from `end`, then `awaitedCount` asks that it awaits, each
// holding a reference to its source, then `reachCount` lists that it reaches (DrawReach). The block holds pointers into
// itself, so it never moves once frozen.
struct DrawList {
    mutable Atomic<uint32_t> references;    // changes behind const, as holders retain and release the list
    DrawRecording* PR_NULLABLE recording;   // while it is recorded, and null once frozen
    const uint8_t* PR_NULLABLE data;        // the block, once frozen
    uint32_t end;
    uint32_t capacity;                      // the bytes of the block
    uint64_t id;
    PrDrawListFacts facts;
    uint32_t resourceCount;
    uint32_t awaitedCount;                  // the asks that it awaits (PrDrawAwaited), after its references
    uint32_t depth;                         // how deep scopes and embedded lists nest in it (prDrawListDepth)
    uint32_t reachCount;                    // zero for a list that embeds none, which reaches itself alone
    uint64_t walkItems;                     // what a walk of it visits (prDrawListWalkItems)
    uint64_t distinctItems;                 // the distinct items that it reaches (prDrawListDistinctItems)

    // Its keyed index (draw_keyed.h), found the first time a reader asks, which the list owns.
    mutable Atomic<DrawKeyedIndex*> keyed;
};

// Returns the bytes of a geometry of `kind` inline in a record: the member of PrDrawGeometry's union, a polyline's
// header, whose arrays follow it, or a path's pointer.
uint32_t drawGeometryBytes(PrDrawGeometryKind kind);

// A reference that a list or a filter holds, released by calling `release` with `context`.
struct DrawResource {
    void (*release)(void* PR_NULLABLE context);
    void* PR_NULLABLE context;
};

// A list that another reaches through its embeds, and the items that it records itself. A list keeps a sample of the
// lists that it reaches, itself among them, from which the distinct items that it reaches are estimated: those of the
// kDrawReachSample lists of the highest priority, each a list's items over a uniform hash of its id, and the threshold
// that the next highest sets (priority sampling, Duffield, Lund and Thorup). The samples of lists merge into the sample
// of what they reach together, as an embed merges them, each list counted once however many ways reach it, so finding
// it costs a sample's length an embed. A list that reaches fewer lists than a sample holds keeps them all, and its
// count is exact.
struct DrawReach {
    uint64_t id;
    uint64_t items;
};

// The lists that a sample holds: those it estimates from, and the one whose priority is the threshold.
constexpr uint32_t kDrawReachSample = 16;
constexpr uint32_t kDrawReachKept = kDrawReachSample + 1;

// The offset of no record: of a scope that records nothing, or of a list's root.
constexpr uint32_t kDrawNoRecord = 0xffffffffu;

// The counts of a recording's arrays, which removing what was recorded after them restores.
struct DrawMark {
    uint32_t fixups;
    uint32_t resources;
    uint32_t awaited;
};

// A scope that is open in a list.
struct DrawOpenScope {
    uint32_t record;             // the offset of its record, or kDrawNoRecord for a scope that records nothing
    DrawMark before;             // the counts of the list's arrays before its record, which removing it restores
    PrDrawListFacts children;    // of what is recorded in it so far, in its space
    uint32_t depth;              // the scopes with records open from the root to it, itself included
    bool knockout;               // a knockout layer, whose children composite against its initial state
    bool over;                   // deeper than kPrDrawMaxDepth, or inside such a scope: its pop removes it
};

// What a list holds while it is recorded, freed when it is frozen.
struct DrawRecording {
    // The block of the list being recorded, which the list takes when it is frozen. Every offset in the recording is
    // from its start.
    uint8_t* PR_NULLABLE data;
    uint32_t used;
    uint32_t capacity;

    // The offsets of the pointers in the block that point into it, which move with it when it grows.
    RawArray<uint32_t> fixups;

    RawArray<DrawResource> resources;  // what the items reference, released if their scope is removed
    RawArray<PrDrawAwaited> awaited;   // each once, holding a reference to its source
    RawArray<DrawOpenScope> open;      // the root, then each open scope, innermost last

    // The offsets of the brush and the stroke copied last, or kDrawNoRecord. An item whose brush or stroke equals one
    // of them shares the copy, so that items recorded in one paint store it once.
    uint32_t lastBrush;
    uint32_t lastStroke;
    uint32_t deepest;           // how deep what is recorded nests, as the list's depth
    uint64_t walkItems;         // the items recorded, and those of the lists that they embed
    uint64_t ownItems;          // the items recorded
    RawArray<DrawReach> reach;  // a sample of the lists that the embeds reach (DrawReach)
};

// Releases each of `count` references.
void drawResourcesRelease(const DrawResource* PR_NULLABLE resources, uint32_t count);

// Adds to `resources` a reference to what `source` draws from: its list or its texture.
void drawSourceRetain(const PrDrawSource& source, RawArray<DrawResource>* resources);

// Returns a number unique to a list or a filter for the life of the process.
uint64_t drawNextId();

// ---------------------------------------------------------------------------------------------------------------------
// Facts of scopes, by the rules that lists and scenes share

// The regions of facts whose regions cannot be bounded, as a transform's that reaches past the floats does.
constexpr PrRect kDrawEverywhere{-kPrF32Max, -kPrF32Max, kPrF32Max, kPrF32Max};

// Adds what `facts` covers and reads to `into`.
void drawFactsMerge(PrDrawListFacts& into, const PrDrawListFacts& facts);

// Returns true if what `facts` describes may change a pixel.
bool drawFactsPaint(const PrDrawListFacts& facts);

// Returns true if what `facts` describes may change a pixel or holds regions, which a recording keeps.
bool drawFactsHold(const PrDrawListFacts& facts);

// Returns the facts of a scroll scope over children whose facts are `children`, which a play moves by minus any offset
// in `range`.
PrDrawListFacts drawScrollFacts(PrRect range, const PrDrawListFacts& children);

// Returns the facts of a scope over children whose facts are `children`, in the space around the scope. A transform
// that collapses the plane draws nothing but the pixels written inside it. A layer's bounds are used as they are
// (drawLayerTakeBounds).
PrDrawListFacts drawTransformFacts(const PrDrawTransform& transform, const PrDrawListFacts& children);
PrDrawListFacts drawClipFacts(const PrDrawClip& clip, const PrDrawListFacts& children);
PrDrawListFacts drawLayerFacts(const PrDrawLayer& layer, const PrDrawListFacts& children);

// Gives a layer without bounds the bounds of its children, unless they are unbounded or reach past them in target
// pixels, or write pixels, whose bounds are not in the layer's space, or its operator changes what lies outside them.
void drawLayerTakeBounds(PrDrawLayer& layer, const PrDrawListFacts& children);

// Returns the clip that a clip scope records for `clip`: a path that outlines a rectangle becomes that rectangle.
PrDrawClip drawClipNormalize(const PrDrawClip& clip);

// ---------------------------------------------------------------------------------------------------------------------
// Copying

// Opens the scope `item` in `list`, with its value, as the call that recorded it did.
void drawPushScope(PrDrawList* list, PrDrawItem item);

// Records `item`, with its children if it is a scope, into `list` as the calls that recorded it would, with the values
// of its scopes. A play's flattening records the items that it does not change so.
void drawRecordItem(PrDrawList* list, PrDrawItem item);

} // namespace pr_impl

// C opaque types
struct PrDrawList : pr_impl::DrawList {};

PR_ASSUME_NONNULL_END
