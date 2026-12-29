// Forma's command menu: a search over a list of commands, which the keyboard moves through and chooses from while focus
// stays in the search, in a page or in a palette over the window. A menu whose list virtualizes searches commands past
// counting, as it creates only the items near what the list shows (prFormaVirtualList).

#pragma once

#include "pr/forma_text_field.h"
#include "pr/icon.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A command menu: its key, its text, which the caller holds and passes in each round, the text shown faint while the
// text is empty, its name, the greatest height of its list in px, past which it scrolls, or 0 for the default, whether
// its list virtualizes, and for one that does, about how tall each item is, or 0 for a small control's height.
typedef struct PrFormaCommand {
    PrUiKey key;
    PrStringView text;
    PrStringView placeholder;
    PrStringView name;
    float height;                   // px
    bool virtualized;
    float rowSize;                  // px
} PrFormaCommand;

// Creates a command menu that fills the width of `parent`: a search above the list of the commands that the caller
// gives for its text. Returns the list, which the caller fills with groups and items, or with the items of its window
// if it virtualizes, without groups, and writes what the user did to its text to `change`, if it is not null.
//
// Focus stays in the search. The first item is active as the text changes, Down and Up make the next or the previous
// item active, wrapping, past those that are disabled, and the pointer makes the item that it moves onto active. Enter
// chooses the active item, as a press on an item does.
PrLayoutNode prFormaCommand(PrUiBuilder* builder, PrLayoutNode parent, PrFormaCommand command,
    PrFormaTextChange* PR_NULLABLE change);

// A command palette: a command menu in a modal dialog near the top of the window, whether it is open, bound to the
// caller's state, and the menu.
typedef struct PrFormaCommandDialog {
    bool* open;
    PrFormaCommand command;
} PrFormaCommandDialog;

// Creates a command palette over the window that shows `parent`, as prFormaCommand creates a menu, and returns its
// list, or none while it is closed. It is a modal dialog as prFormaDialog creates one, with focus in its search as it
// opens. Choosing an item closes it, and so do Escape and a press outside it, and focus goes back to where it was.
PrLayoutNode prFormaCommandDialog(PrUiBuilder* builder, PrLayoutNode parent, PrFormaCommandDialog dialog,
    PrFormaTextChange* PR_NULLABLE change);

// A command menu that an element opens, as a button whose label is what was chosen last: whether it is open, bound to
// the caller's state, the menu, where it opens, and its width in px, or 0 for the default.
typedef struct PrFormaCommandPopover {
    bool* open;
    PrFormaCommand command;
    PrFormaSide side;
    PrFormaAlign align;
    float width;
} PrFormaCommandPopover;

// Creates the command menu that `trigger` opens, as prFormaCommand creates a menu, and returns its list, or none while
// it is closed. Activating the trigger opens and closes it, with focus in its search as it opens. Choosing an item
// closes it, and so do Escape and a press outside it, and focus goes back to the trigger. The trigger declares that it
// expands, and whether it is expanded.
PrLayoutNode prFormaCommandPopover(PrUiBuilder* builder, PrLayoutNode trigger, PrFormaCommandPopover popover,
    PrFormaTextChange* PR_NULLABLE change);

// Creates a group of items in `list`, a command menu's list that does not virtualize, under `heading`, if it is not
// empty, and returns the group, which the caller fills with items.
PrLayoutNode prFormaCommandGroup(PrUiBuilder* builder, PrLayoutNode list, PrStringView heading);

// An item of a command menu: its key, which is not zero, its index among the list's items, which a list that
// virtualizes places it by, its label, what tells it from others like it, shown faint after its label, or none, whether
// a dot marks it, as a place with something unsaved, its badge, as a count of what is there, what the dot and the badge
// say in words, or none, its shortcut at its end, its icon before its label, or none, and whether it is disabled.
typedef struct PrFormaCommandItem {
    PrUiKey key;
    uint32_t index;
    PrStringView label;
    PrStringView detail;
    bool dot;
    PrStringView badge;
    PrStringView description;
    PrStringView shortcut;
    PrIconKind icon;
    bool disabled;
} PrFormaCommandItem;

// Creates an item in `parent`, a command menu's list or a group of it, lit while it is active. The caller runs its
// command once it is chosen (prFormaActivated).
PrLayoutNode prFormaCommandItem(PrUiBuilder* builder, PrLayoutNode parent, PrFormaCommandItem item);

// Creates a rule between the groups of a command menu's list that does not virtualize.
PrLayoutNode prFormaCommandSeparator(PrUiBuilder* builder, PrLayoutNode list);

// Creates the text that a command menu's list shows in place of items, as while none matches its text.
PrLayoutNode prFormaCommandEmpty(PrUiBuilder* builder, PrLayoutNode list, PrStringView text);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
