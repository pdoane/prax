// Forma's toasts: brief notices at the corner of the window that tell the user what happened, as "Message sent", and
// leave by themselves.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The region that shows a window's toasts.
typedef struct PrFormaToaster {
    PrUiKey key;
} PrFormaToaster;

// Creates the region of toasts at the bottom end of the window that shows `parent`, above its content, and returns it.
// The caller creates a toast in it for each notice that it keeps, newest last, which shows at the bottom. The pointer
// passes through the region between its toasts. The region is named "Notifications".
PrLayoutNode prFormaToaster(PrUiBuilder* builder, PrLayoutNode parent, PrFormaToaster toaster);

// A toast: its title and the description below it, its tone, the label of the action that it offers, or empty for none,
// and how many milliseconds it shows, or 0 for the default of 5000, or an infinite number to show until it is closed.
typedef struct PrFormaToast {
    PrUiKey key;
    PrStringView title;
    PrStringView description;
    PrFormaTone tone;
    PrStringView action;
    double milliseconds;
} PrFormaToast;

// Creates a toast in `toaster`, and returns it. Its time runs while the pointer and the focus are away from the region,
// so that it stays while the user reads it or reaches for it.
PrLayoutNode prFormaToast(PrUiBuilder* builder, PrLayoutNode toaster, PrFormaToast toast);

// Returns true if the round closes `toast`: by its close button, its action, or its time running out. The caller drops
// the notice.
bool prFormaToastClosed(PrUiBuilder* builder, PrLayoutNode toast);

// Returns true if the toast's action was activated in the current round, which also closes it.
bool prFormaToastActed(PrUiBuilder* builder, PrLayoutNode toast);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
