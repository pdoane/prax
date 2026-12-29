// Forma's progress bar: how much of a task is done.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The task that a progress bar shows: its key, the fraction done from 0 to 1, whether how much is done is unknown, as
// it is while a task waits, and the name that a reader of the screen hears.
typedef struct PrFormaProgress {
    PrUiKey key;
    float value;
    bool indeterminate;
    PrStringView label;
} PrFormaProgress;

// Creates a progress bar, as wide as its parent gives it. Its fill eases to a new value. While the task is
// indeterminate, a stretch of the fill runs from the start to the end, over and over.
PrLayoutNode prFormaProgress(PrUiBuilder* builder, PrLayoutNode parent, PrFormaProgress progress);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
