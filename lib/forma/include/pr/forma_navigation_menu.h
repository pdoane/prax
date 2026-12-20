// Forma's navigation menu: a site's or an application's main places, as links, and as triggers that open a panel of
// more places below them.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A navigation menu: its key and its name.
typedef struct PrFormaNavigationMenu {
    PrUiKey key;
    PrStringView name;
} PrFormaNavigationMenu;

// Creates a navigation menu, a row that the caller fills with links and triggers, and returns it. Each link and trigger
// is a stop of Tab, as the places of a site's navigation are. One panel is open at most: while one is, the pointer on
// another trigger opens that trigger's panel instead.
PrLayoutNode prFormaNavigationMenu(PrUiBuilder* builder, PrLayoutNode parent, PrFormaNavigationMenu menu);

// A link of a navigation menu: its key, its label, and whether it is the link of the current page.
typedef struct PrFormaNavigationLink {
    PrUiKey key;
    PrStringView label;
    bool current;
} PrFormaNavigationLink;

// Creates a link in `menu`, and returns it. The caller goes to its place as it is activated (prFormaActivated).
PrLayoutNode prFormaNavigationLink(PrUiBuilder* builder, PrLayoutNode menu, PrFormaNavigationLink link);

// A trigger of a navigation menu: its key, its label, which names its panel too, and its panel's width in px, or 0 for
// its content's.
typedef struct PrFormaNavigationTrigger {
    PrUiKey key;
    PrStringView label;
    float width;
} PrFormaNavigationTrigger;

// Creates a trigger in `menu`, and returns its panel, below it, which the caller fills with items, or none while it is
// closed. The pointer opens the panel as it rests on the trigger, and it stays open while the pointer is on the trigger
// or the panel, and a moment after. A press on the trigger opens and closes it. Enter, Space or Down open it with focus
// on its first item, and Escape closes it, giving focus back to the trigger. The trigger declares that it expands, and
// whether it is expanded.
PrLayoutNode prFormaNavigationTrigger(PrUiBuilder* builder, PrLayoutNode menu, PrFormaNavigationTrigger trigger);

// A place in a trigger's panel: its key, its title, the line below it that tells of it, and whether it is the current
// page.
typedef struct PrFormaNavigationItem {
    PrUiKey key;
    PrStringView title;
    PrStringView description;
    bool current;
} PrFormaNavigationItem;

// Creates a place in `panel`, a link that the caller goes to as it is activated, which closes the panel.
PrLayoutNode prFormaNavigationItem(PrUiBuilder* builder, PrLayoutNode panel, PrFormaNavigationItem item);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
