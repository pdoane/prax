// Plays: what a renderer or a writer draws. A play is a list, the values that it gives the keyed scopes of the list,
// and the plays that fill the list's slots.
//
// A value names a key, and every scope of that key in the list and in the lists that it embeds takes it: the offset of
// a scroll scope (prDrawPushScroll), and the opacity, projection and transform of a keyed layer (PrDrawLayer::key). A
// compositor gives them on its own thread, so that a scroll or an animation of a layer records nothing. A slot's fill
// is a play of its own, whose values its own list's scopes take.
//
// What a renderer keeps from a play keys on the identity of its lists (prDrawListId): a list that holds still is not
// planned again, wherever and with whatever values it plays.

#pragma once

#include "pr/base.h"
#include "pr/draw.h"
#include "pr/draw_items.h"
#include "pr/draw_list.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Which values a value gives.
enum {
    PrDrawValueFlag_Scroll = 1 << 0,
    PrDrawValueFlag_Opacity = 1 << 1,
    PrDrawValueFlag_Transform = 1 << 2,
    PrDrawValueFlag_Projection = 1 << 3,
};
typedef uint8_t PrDrawValueFlags;

// The values that a play gives the scopes of `key`.
typedef struct PrDrawValue {
    uint64_t key;
    PrDrawValueFlags flags;
    float opacity;                  // a keyed layer's opacity
    PrDVec2 scroll;                 // a scroll scope's offset, within its range: its content moves by minus it
    PrDrawTransform transform;      // applies around a keyed layer
    PrMatrix4 projection;           // a keyed layer's projection; the layer's bounds must be known
} PrDrawValue;

// The play that fills a slot (below).
typedef struct PrDrawSlotFill PrDrawSlotFill;

// What a renderer or a writer draws: a list, with values for keys of its scopes, each key at most once, and the plays
// that fill its slots, each slot at most once. A play is read during the call that it is passed to; what it names stays
// alive until the frame that drew it is done.
typedef struct PrDrawPlay {
    const PrDrawList* PR_NULLABLE list;
    const PrDrawValue* PR_NULLABLE values;
    uint32_t valueCount;
    uint32_t slotCount;
    const PrDrawSlotFill* PR_NULLABLE slots;
} PrDrawPlay;

// The play that fills the slots of `key`. A play does not fill a slot with itself, directly or through its fills.
struct PrDrawSlotFill {
    uint64_t key;
    PrDrawPlay play;
};

// Records `play` into `list`'s current list as one drawing with no keys and no slots: each scroll scope as the
// translation of its offset, each keyed layer as a layer with its values, and each slot as its fill, cut to its bounds.
// For a reader that needs a list, such as a writer, or a document that embeds another.
void prDrawPlayRecord(PrDrawList* list, const PrDrawPlay* play);

// Returns `play` recorded into a list of its own (prDrawPlayRecord), with a reference for the caller: the play's list
// itself if it holds no keyed scope and no slot, or null for a play of no list.
const PrDrawList* PR_NULLABLE prDrawPlayList(const PrDrawPlay* play);

// Returns what `play` covers and reads, in the space that it draws in, as its values place it: its list's facts, but
// for the keyed layers that its values give a transform or a projection, which cover where those values place them, and
// the scopes around them. A slot covers its bounds; what its fill reads, the fill's own facts say. The facts of a play
// of no list are empty. The list finds what this needs once for its life (each scope's keyed layers, and the facts of
// what no value moves), so the cost follows the keyed layers and the scopes on the way to them, not the size of the
// list.
PrDrawListFacts prDrawPlayFacts(const PrDrawPlay* play);

// Returns the facts of `item` of `list` as `play` places it (prDrawPlayFacts), in the space that the item is recorded
// in. `list` is the play's list or one that it embeds.
PrDrawListFacts prDrawPlayItemFacts(const PrDrawPlay* play, const PrDrawList* list, PrDrawItem item);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
