// Forma's alert: a callout that tells the user something about the view.

#pragma once

#include "pr/forma.h"
#include "pr/icon.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// What an alert says: its key, its title, the text below it, its tone, and the icon before them, or none. Warning and
// Danger interrupt a reader of the screen, and the others wait for one.
typedef struct PrFormaAlert {
    PrUiKey key;
    PrStringView title;
    PrStringView description;
    PrFormaTone tone;
    PrIconKind icon;
} PrFormaAlert;

// Creates an alert, as wide as its parent gives it, and returns the column of its text, below which the caller may add
// actions.
PrLayoutNode prFormaAlert(PrUiBuilder* builder, PrLayoutNode parent, PrFormaAlert alert);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
