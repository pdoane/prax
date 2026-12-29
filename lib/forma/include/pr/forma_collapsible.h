// Forma's collapsible: a section whose content a trigger shows and hides, as the advanced settings of a form.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A collapsible: whether it is open, bound to the caller's state or kept on the collapsible if `open` is null, the
// label of its trigger, and whether it is disabled.
typedef struct PrFormaCollapsible {
    PrUiKey key;
    bool* PR_NULLABLE open;
    PrStringView label;
    bool disabled;
} PrFormaCollapsible;

// Creates a collapsible: its trigger, a row as wide as its parent that shows its label, and below it, while it is open,
// its content. Returns the content, a column, or none while it is closed. Activating the trigger opens and closes it,
// and the trigger declares that it expands, and whether it is expanded.
PrLayoutNode prFormaCollapsible(PrUiBuilder* builder, PrLayoutNode parent, PrFormaCollapsible collapsible);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
