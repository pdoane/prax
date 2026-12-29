// Forma's card: a group of content on the surface, above the canvas.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// How a card lifts from the canvas: by its border alone, or by a shadow too.
enum {
    PrFormaCardElevation_Flat,
    PrFormaCardElevation_Raised,
};
typedef uint8_t PrFormaCardElevation;

// A card: its key, and how it lifts from the canvas.
typedef struct PrFormaCard {
    PrUiKey key;
    PrFormaCardElevation elevation;
} PrFormaCard;

// Creates a card, a column of the caller's content with padding and gaps at the forma's density, and returns the node
// that the content is created under.
PrLayoutNode prFormaCard(PrUiBuilder* builder, PrLayoutNode parent, PrFormaCard card);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
