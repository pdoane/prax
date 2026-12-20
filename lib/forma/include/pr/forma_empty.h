// Forma's empty state: what a view shows while it has nothing to show, as a list with no items or a search with no
// results.

#pragma once

#include "pr/forma.h"
#include "pr/icon.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// An empty state: its key, the icon above its title, or none, its title, which says what is missing, its description,
// which says why or what to do, and whether a dashed outline marks where the content would be.
typedef struct PrFormaEmpty {
    PrUiKey key;
    PrIconKind icon;
    PrStringView title;
    PrStringView description;
    bool outlined;
} PrFormaEmpty;

// Creates an empty state, centered in the width that its parent gives it, and returns the place below its text where
// the caller creates what to do about it, as a row of buttons or a link.
PrLayoutNode prFormaEmpty(PrUiBuilder* builder, PrLayoutNode parent, PrFormaEmpty empty);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
