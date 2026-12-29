// Forma's popover: a raised panel of content that an element opens and closes, as a share sheet or a filter's options.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A popover: its key among what floats from its trigger, whether it is open, bound to the caller's state or kept on the
// trigger if `open` is null, the name of its dialog, where it opens, and its width in px, or 0 for its content's.
typedef struct PrFormaPopover {
    PrUiKey key;
    bool* PR_NULLABLE open;
    PrStringView name;
    PrFormaSide side;
    PrFormaAlign align;
    float width;
} PrFormaPopover;

// Creates the popover that `trigger` opens, and returns its content, a column, or none while it is closed. Activating
// the trigger opens and closes it, and Escape or a press outside both closes it. Focus moves into the popover as it
// opens, and back to the trigger as it closes. The trigger declares that it expands, and whether it is expanded.
PrLayoutNode prFormaPopover(PrUiBuilder* builder, PrLayoutNode trigger, PrFormaPopover popover);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
