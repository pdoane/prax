// Forma's context menu: the commands for what the user points at or has focus on, as a file's Rename and Delete, which
// a secondary click or the Menu key opens.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A context menu: its key among what floats from its host, whether it is open, bound to the caller's state or kept on
// the host if `open` is null, its name, and its least width in px.
typedef struct PrFormaContextMenu {
    PrUiKey key;
    bool* PR_NULLABLE open;
    PrStringView name;
    float minWidth;
} PrFormaContextMenu;

// Creates the context menu of `host`, which offers it in the round (PrUiFlag_ContextMenu), and returns the menu, which
// the caller fills with a menu's items (pr/forma_menu.h), or none while it is closed. A request for a context menu
// within the host opens it (prUiMenuRequested): a secondary click, or a Control-click on Apple's platforms, at the
// pointer, and the Menu key, Shift+F10 or an assistive technology's action below the focused node. Focus moves to the
// menu's first item as it opens, and Up, Down, Home and End move it among the items. Choosing an item, Escape, Tab or a
// press outside the menu closes it, and focus goes back to where it was. A request while the menu is open moves it.
PrLayoutNode prFormaContextMenu(PrUiBuilder* builder, PrLayoutNode host, PrFormaContextMenu menu);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
