// Forma's hover card: a card of more about what the pointer rests on, as a link's preview.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A hover card: its key among what floats from its anchor, where it shows, and its width in px, or 0 for its content's.
typedef struct PrFormaHoverCard {
    PrUiKey key;
    PrFormaSide side;
    PrFormaAlign align;
    float width;
} PrFormaHoverCard;

// Creates the hover card of `anchor`, and returns its content, a column, or none while it is hidden. It shows once the
// pointer has rested on the anchor for a moment, and while the anchor has visible focus, and stays while the pointer is
// over the anchor or the card, so that the pointer can move into it. It hides a moment after the pointer leaves both
// and the anchor's focus, and Escape hides it until the pointer and the focus leave the anchor. It takes no focus, and
// holds what the anchor shows more of, which a reader of the screen reaches through the anchor itself.
PrLayoutNode prFormaHoverCard(PrUiBuilder* builder, PrLayoutNode anchor, PrFormaHoverCard card);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
