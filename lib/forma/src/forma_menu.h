// What Forma's menus share: the panel of a menu that a trigger opens, of a context menu, and of a submenu.

#pragma once

#include "pr/forma_menu.h"

#include "forma/src/forma.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A menu's panel: the element that it floats from, its key among the context's portals, the node that it floats
// against, or none to float against the anchor rect of where it floats, where it floats, when it began to show, from
// which it animates in (formaShownAt), its name, its least width in px, or zero for the default, whether focus moves
// into it as it opens, the element whose presses do not dismiss it, if any, and whether it is the root of its menus,
// which a choice or Tab anywhere among them closes.
struct FormaMenuPanel {
    PrLayoutNode from;
    PrUiKey key;
    PrLayoutNode anchor;
    PrAppPopupPlacement placement;
    PrClockTime shownAt;
    PrStringView name;
    float minWidth;
    bool takesFocus;
    PrLayoutNode keeps;
    bool root;
};

// Creates the panel of a menu, a column of items that Up, Down, Home and End move focus among, and returns it. Closes
// `open` as the round dismisses the panel, by Escape or by a press outside it and outside `keeps`, and for a root, as
// the round chooses an item among its menus or Tab leaves them. The round that closes the menu still shows it.
UiElement formaMenuPanel(UiBuilder& ui, FormaMenuPanel panel, bool& open);

// Creates a choice that is on or off in `menu`, marked while it is on, which flips its value as it is activated: as an
// edit gesture if `edits` (prFormaMenuCheck), or else plainly, for a value that the caller changes on its own.
UiElement formaMenuCheck(UiBuilder& ui, PrLayoutNode menu, PrFormaMenuCheck check, bool edits);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
