// Forma's sidebar: the places of an application down one side of its window, in groups, which collapses off the window
// or to a rail of their icons.

#pragma once

#include "pr/forma.h"
#include "pr/icon.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// How a sidebar collapses: off the window, to a rail of its items' icons, or not at all.
enum {
    PrFormaSidebarCollapse_Offcanvas,
    PrFormaSidebarCollapse_Icons,
    PrFormaSidebarCollapse_None,
};
typedef uint8_t PrFormaSidebarCollapse;

// A sidebar: its key, its name, which names it as navigation, whether it is open, which the caller holds, or the
// sidebar keeps if `open` is null, how it collapses, whether it lies at the end of its parent rather than the start,
// whether it floats as a card apart from the window's edge, and its width in px while it is open, or zero for the
// forma's.
typedef struct PrFormaSidebar {
    PrUiKey key;
    PrStringView name;
    bool* PR_NULLABLE open;
    PrFormaSidebarCollapse collapse;
    bool end;
    bool floating;
    float width;
} PrFormaSidebar;

// Creates a sidebar in `parent`, a row that it is as tall as, and returns it: a column that the caller fills with what
// stays at its top, its content (prFormaSidebarContent), and what stays at its bottom. Returns none while it is
// collapsed off the window. It moves between its open and collapsed widths, taking no input while it moves off. A rail
// along its inner edge opens and closes it on a click, as its trigger does (prFormaSidebarTrigger) for the keyboard.
PrLayoutNode prFormaSidebar(PrUiBuilder* builder, PrLayoutNode parent, PrFormaSidebar sidebar);

// Creates the content of `sidebar`, which must be a sidebar itself: a column of its groups and items, which scrolls
// between what is above and below it. Its items are one stop of Tab, at the current item, and Up and Down move among
// them, as among the places of an application's source list.
PrLayoutNode prFormaSidebarContent(PrUiBuilder* builder, PrLayoutNode sidebar);

// A group of a sidebar's items: its key, its label, which names it, whether its items scroll by themselves below the
// label rather than with the content, and the most of the content's height that it then takes, in percent, or zero for
// as much as the other groups leave.
typedef struct PrFormaSidebarGroup {
    PrUiKey key;
    PrStringView label;
    bool scrolls;
    float maxHeight;                // percent
} PrFormaSidebarGroup;

// Creates a group in `parent`, within a sidebar's content: its label, which folds away while the sidebar is collapsed
// to its icons, over a column of items, which it returns for the caller to fill.
PrLayoutNode prFormaSidebarGroup(PrUiBuilder* builder, PrLayoutNode parent, PrFormaSidebarGroup group);

// An item of a sidebar: its key, its label, its icon, or none, whether it is the place that the application shows, text
// at its end, as a count of what is new there, whether a dot marks it, as a place with something unsaved, before the
// text at its end, an icon before both that says how the place stands, in the color of its tone, or none, what the
// status, the dot and the badge say in words, or none, and whether it is disabled.
typedef struct PrFormaSidebarItem {
    PrUiKey key;
    PrStringView label;
    PrIconKind icon;
    bool current;
    PrStringView badge;
    bool dot;
    PrIconKind status;
    PrFormaTone statusTone;
    PrStringView description;
    bool disabled;
} PrFormaSidebarItem;

// Creates an item in `parent`, within a sidebar's content, and returns it. The caller asks whether it was activated
// (prFormaActivated). It is a link, which declares the current page while it is current. While the sidebar is collapsed
// to its icons, the item shows its icon alone, and its label as a tooltip. An item with a description always has a
// tooltip, of its label, which the sidebar may cut, and its description.
PrLayoutNode prFormaSidebarItem(PrUiBuilder* builder, PrLayoutNode parent, PrFormaSidebarItem item);

// An item of a sidebar that shows and hides a submenu of items below it: its key, its label, its icon, or none, whether
// its submenu is open, which the caller holds, or the item keeps if `open` is null, and whether it is disabled.
typedef struct PrFormaSidebarSubmenu {
    PrUiKey key;
    PrStringView label;
    PrIconKind icon;
    bool* PR_NULLABLE open;
    bool disabled;
} PrFormaSidebarSubmenu;

// Creates an item in `parent`, within a sidebar's content, that shows and hides a submenu. Returns the submenu, a
// column of items that the caller fills, or none while it is closed or the sidebar is collapsed to its icons.
// Activating the item opens and closes the submenu, and opens a sidebar collapsed to its icons. The arrow toward the
// end opens it, and the arrow toward the start closes it, or from an item of the submenu goes back to the item. The
// item declares that it expands, and whether it is expanded.
PrLayoutNode prFormaSidebarSubmenu(PrUiBuilder* builder, PrLayoutNode parent, PrFormaSidebarSubmenu submenu);

// The trigger of a sidebar: its key, its label, which names it, or none for "Sidebar", whether the sidebar is open,
// which the caller holds and passes to the sidebar too, and the sidebar that it opens and closes, or none.
typedef struct PrFormaSidebarTrigger {
    PrUiKey key;
    PrStringView label;
    bool* open;
    PrLayoutNode sidebar;
} PrFormaSidebarTrigger;

// Creates a button that opens and closes a sidebar, and shows its icon alone, and returns it. It declares that it
// expands, whether the sidebar is open, and that it controls the sidebar while the sidebar shows.
PrLayoutNode prFormaSidebarTrigger(PrUiBuilder* builder, PrLayoutNode parent, PrFormaSidebarTrigger trigger);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
