// Forma's menu: a list of commands and choices that an element opens, as a button's "More" menu or a toolbar's "View"
// menu.

#pragma once

#include "pr/forma.h"
#include "pr/icon.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A menu: its key among what floats from its trigger, whether it is open, bound to the caller's state or kept on the
// trigger if `open` is null, its name, where it opens, and its least width in px.
typedef struct PrFormaMenu {
    PrUiKey key;
    bool* PR_NULLABLE open;
    PrStringView name;
    PrFormaSide side;
    PrFormaAlign align;
    float minWidth;
} PrFormaMenu;

// Creates the menu that `trigger` opens, and returns it, or none while it is closed. Activating the trigger opens and
// closes it, and Down or Up on the trigger opens it. Focus moves to the menu's first item as it opens, and Up, Down,
// Home and End move it among the items. Activating an item, Escape, Tab or a press outside closes the menu, and focus
// goes back to the trigger. The trigger declares that it expands, and whether it is expanded.
PrLayoutNode prFormaMenu(PrUiBuilder* builder, PrLayoutNode trigger, PrFormaMenu menu);

// A command of a menu: its label, the shortcut that runs it too, shown at the end, the icon before its label, or none,
// whether it destroys something, which its label's color says, and whether it is disabled.
typedef struct PrFormaMenuItem {
    PrUiKey key;
    PrStringView label;
    PrStringView shortcut;
    PrIconKind icon;
    bool danger;
    bool disabled;
} PrFormaMenuItem;

// Creates a command in `menu`. Activating it closes the menu, and the caller runs the command (prFormaActivated).
PrLayoutNode prFormaMenuItem(PrUiBuilder* builder, PrLayoutNode menu, PrFormaMenuItem item);

// A choice of a menu that is on or off: its label, its shortcut, the bound value that it flips, and whether it is
// disabled.
typedef struct PrFormaMenuCheck {
    PrUiKey key;
    PrStringView label;
    PrStringView shortcut;
    bool* value;
    bool disabled;
} PrFormaMenuCheck;

// Creates a choice that is on or off in `menu`, marked while it is on. Activating it flips the value, as an edit
// gesture (prUiEdit), and closes the menu.
PrLayoutNode prFormaMenuCheck(PrUiBuilder* builder, PrLayoutNode menu, PrFormaMenuCheck check);

// A choice of a menu among others: its label, whether it is the selected one, and whether it is disabled.
typedef struct PrFormaMenuRadio {
    PrUiKey key;
    PrStringView label;
    bool selected;
    bool disabled;
} PrFormaMenuRadio;

// Creates a choice among others in `menu`, marked while it is selected. Activating it closes the menu, and the caller
// selects it (prFormaActivated).
PrLayoutNode prFormaMenuRadio(PrUiBuilder* builder, PrLayoutNode menu, PrFormaMenuRadio radio);

// An item of a menu that opens a submenu: its label, which names the submenu too, the icon before its label, or none,
// whether it is disabled, and the submenu's least width in px.
typedef struct PrFormaMenuSub {
    PrUiKey key;
    PrStringView label;
    PrIconKind icon;
    bool disabled;
    float minWidth;
} PrFormaMenuSub;

// Creates an item in `menu` that opens a submenu at its end, and returns the submenu, which the caller fills with items
// as it fills a menu, or none while it is closed. The pointer opens the submenu as it rests on the item, and Enter,
// Space or the arrow toward the end of the line open it and move focus into it. The arrow toward the start of the line
// or Escape closes it, and focus goes back to the item, and so does focus on another item of `menu`. Choosing an item
// of the submenu closes every menu that it opened from, and Tab leaves them all. The item declares that it opens a
// menu, and whether it is open.
PrLayoutNode prFormaMenuSub(PrUiBuilder* builder, PrLayoutNode menu, PrFormaMenuSub sub);

// A caption above a group of a menu's items.
typedef struct PrFormaMenuLabel {
    PrUiKey key;
    PrStringView text;
} PrFormaMenuLabel;

// Creates a caption in `menu`.
PrLayoutNode prFormaMenuLabel(PrUiBuilder* builder, PrLayoutNode menu, PrFormaMenuLabel label);

// A rule between groups of a menu's items.
typedef struct PrFormaMenuSeparator {
    PrUiKey key;
} PrFormaMenuSeparator;

// Creates a rule in `menu`.
PrLayoutNode prFormaMenuSeparator(PrUiBuilder* builder, PrLayoutNode menu, PrFormaMenuSeparator separator);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
