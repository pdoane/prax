// Forma's menubar: a row of menu titles along the top of a window or a panel, as File, Edit and View, each opening its
// menu.

#pragma once

#include "pr/forma_menu.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A menubar: its key and its name.
typedef struct PrFormaMenubar {
    PrUiKey key;
    PrStringView name;
} PrFormaMenubar;

// Creates a menubar, a row that the caller fills with menus, and returns it. One title is in the order of Tab, the one
// that last had focus, and Left and Right move focus among the titles. While a menu is open, the pointer on another
// title opens that title's menu instead, and Left and Right that no item of the open menu takes open the menu before or
// after it, wrapping, in the direction of the text.
PrLayoutNode prFormaMenubar(PrUiBuilder* builder, PrLayoutNode parent, PrFormaMenubar menubar);

// A menu of a menubar: its key, the label of its title, which names the menu too, whether it is disabled, and the
// menu's least width in px.
typedef struct PrFormaMenubarMenu {
    PrUiKey key;
    PrStringView label;
    bool disabled;
    float minWidth;
} PrFormaMenubarMenu;

// Creates a title in `menubar`, and returns its menu, which the caller fills with items as it fills a menu
// (prFormaMenuItem), or none while it is closed. The title opens and closes it as a menu's trigger does (prFormaMenu).
PrLayoutNode prFormaMenubarMenu(PrUiBuilder* builder, PrLayoutNode menubar, PrFormaMenubarMenu menu);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
