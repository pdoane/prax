// Forma's spinner: a ring that turns while something loads.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A spinner: its key, what loads, which a reader of the screen hears, and its side in px, or zero for the side of a
// line of text.
typedef struct PrFormaSpinner {
    PrUiKey key;
    PrStringView label;
    float size;
} PrFormaSpinner;

// Creates a spinner, which turns once a second.
PrLayoutNode prFormaSpinner(PrUiBuilder* builder, PrLayoutNode parent, PrFormaSpinner spinner);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
