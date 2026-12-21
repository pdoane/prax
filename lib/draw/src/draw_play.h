// Plays' internals: the index of a play's values and slot fills, which the planner and the flattening of plays read.

#pragma once

#include "pr/draw_play.h"
#include "pr/hash_index.h"
#include "pr/raw_array.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A play's values and fills, by key, and the index of each fill's play.
struct DrawPlayIndex {
    const PrDrawPlay* play;
    KeyIndex values;
    KeyIndex slots;
    RawArray<DrawPlayIndex* PR_NULLABLE> fills; // by the play's slots, null for one that nests too deep to draw
    PrDrawPictureFlags flags;                   // what its picture and the plays that fill its slots may read and add
                                                // to
};

// The indexes of a play and the plays that fill its slots, which keep their storage from one play to the next.
struct DrawPlays {
    RawArray<DrawPlayIndex*> indexes;
    uint32_t used;
};

// Indexes `play` and the plays that fill its slots, and returns the play's index, valid until the next begin.
const DrawPlayIndex* drawPlaysBegin(DrawPlays* plays, const PrDrawPlay* play);

// Frees the indexes.
void drawPlaysReset(DrawPlays* plays);

// Returns the play's value of `key`, or null.
const PrDrawValue* PR_NULLABLE drawPlayValue(const DrawPlayIndex* index, uint64_t key);

// Returns the index of the play that fills the slot `key`, or null.
const DrawPlayIndex* PR_NULLABLE drawPlaySlot(const DrawPlayIndex* index, uint64_t key);

// Returns what the play's picture and the plays that fill its slots may read and add to (DrawPlayIndex::flags).
PrDrawPictureFlags drawPlayFlags(const PrDrawPlay& play);

// Returns the keyed layer `layer` with the play's value of its key in place of its own: its opacity and projection, and
// writes the transform that applies around it, or null for none. `projection` holds the value's projection.
PrDrawLayer drawLayerPlayed(const PrDrawLayer& layer, const PrDrawValue* PR_NULLABLE value,
    const PrDrawTransform* PR_NULLABLE* PR_NONNULL transform);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
