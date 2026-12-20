// Forma's dialog: a panel over the window that takes its input until the user is done with it, as a form to fill in or
// a question to answer.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A dialog: whether it is open, bound to the caller's state, the control that opens it, or none, its title and the
// description below it, its width in px, or 0 for the default, and whether it asks for a decision, as an alert dialog
// does.
typedef struct PrFormaDialog {
    PrUiKey key;
    bool* open;
    PrLayoutNode trigger;
    PrStringView title;
    PrStringView description;
    float width;
    bool alert;
} PrFormaDialog;

// Creates the dialog, over the window that shows `parent` and a scrim that dims it, and returns its body, a column
// below its title, or none while it is closed. While it is open, nothing beneath it takes input, Tab stays within it,
// and focus starts at its focus default (PrUiFlag_FocusDefault), or else its first control. Escape closes it, and so do
// a press on the scrim and the close button at its corner, unless it asks for a decision, whose caller closes it by the
// answer. Focus goes back to where it was as it closes. Its trigger declares that it opens a dialog, whether it is
// open, and that it controls it while it is.
PrLayoutNode prFormaDialog(PrUiBuilder* builder, PrLayoutNode parent, PrFormaDialog dialog);

// Creates the row of a dialog's or a sheet's actions at the end of `body`, which lays its buttons out at the row's end,
// at the bottom of a sheet.
PrLayoutNode prFormaDialogFooter(PrUiBuilder* builder, PrLayoutNode body);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
