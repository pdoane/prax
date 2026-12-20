// Virtual lists in an immediate-mode frame: the items of a scroll container, of which a build creates only those near
// what the container shows, while the container scrolls over all of them (pr/layout_virtual_list.h). A round asks the
// list for its window, the items to create, and creates the element of each, in order, which the caller styles and
// fills. The list measures each item after layout, and keeps what the container shows where it is as the sizes that it
// learns differ from their estimates. Scrolling, by the user or by the program, moves the list's position among its
// items, and a scroll to the end of the container's range shows the list's end, which holds as the list learns the
// sizes there.
//
// The container is a scroll container along the list's axis. The items lie under an element in it, or under the
// container itself, one after another along the axis with no space between them: space between items is part of the
// items, which have no margins along the axis. What the container's content has before the items and after them, as a
// table's header and footer or the container's padding, scrolls with them, and the list learns its room from each
// layout. A reveal brings an item to the area that the container's scroll padding leaves, as below a header that
// sticks.
//
// A list whose keys move focus among its items moves it by their indices, to items that are not yet created as well as
// to those that are, as lib/ui's focus groups cannot: the arrow keys along its axis move to the next item and the one
// before, Home and End to the first and the last, and the page keys by the scrollport's length. The list reveals the
// item that a key moves to, and focuses it once it creates it, or if the item takes no focus, as one that is disabled,
// the nearest item past it that does, away from the end that the key moved toward for Home and End, and toward it for
// the others. Past the last such item, focus stays where it was. Focus takes no item that the list has not created:
// until it creates the one that focus moves to, the item that holds focus keeps it. A claim on a key nearer the focused
// node takes the key first, as a field's Home does.
//
// A list that follows its end, as a transcript does, opens at its end and stays there as items are added at its end and
// grow, while it shows its end as the last round placed it: a scroll away from its end stops it, and a scroll back, by
// the user or by the program, resumes it. Items added at its start, as older messages that load, leave what it shows in
// place, as they do in every list.
//
// An item that holds focus stays created while it is scrolled away from the window, as an item that the list holds: it
// lies in a holder that takes no room and shows nothing, so that focus, and the keys that reach the item, stay where
// they are until the user scrolls back to it or focus moves.

#pragma once

#include "pr/base.h"
#include "pr/layout_virtual_list.h"
#include "pr/ui.h"
#include "pr/ui_builder.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The items of one scroll container, which the context keeps on the container while each round asks for them.
typedef struct PrUiVirtualList PrUiVirtualList;

// A virtual list: its container and the element that its items lie under, or kPrLayoutNodeNone for the container, both
// created in the current round, the axis that its items follow, X or Y, and whether they follow it from its end, as
// rows of vertical-rl text do along X. Each item that the list gains is estimated by `estimate`, or as `size` px for
// none. The window reaches `overscan` px past the scrollport on each side. With `keys`, the keys move focus among the
// items, each of which is focusable. With `followsEnd`, the list follows its end.
typedef struct PrUiVirtualListDesc {
    PrLayoutNode container;
    PrLayoutNode parent;
    PrUiAxisFlags axis;
    bool reversed;
    PrLayoutVirtualListSizeFn PR_NULLABLE estimate;
    void* PR_NULLABLE context;
    float size;
    float overscan;
    bool keys;
    bool followsEnd;
} PrUiVirtualListDesc;

// Returns the list of the container, as the last round left it, or a new list with no items. The list is valid until
// the round ends. Call during a build, before the list's window.
PrUiVirtualList* prUiVirtualList(PrUi* ui, const PrUiVirtualListDesc* desc);

// Returns the sizes of the list's items, for a caller that reads where an item starts. A caller adds and removes items
// through the list (prUiVirtualListSplice), which follows the item that it holds.
PrLayoutVirtualList* prUiVirtualListSizes(PrUiVirtualList* list);

// Replaces the `removed` items at `at` with `added` items, each estimated, as the caller's model changed since the last
// round (prLayoutVirtualListSplice); or gives the list `count` items, each estimated again (prLayoutVirtualListReset).
// Call before the window.
void prUiVirtualListSplice(PrUiVirtualList* list, uint32_t at, uint32_t removed, uint32_t added);
void prUiVirtualListReset(PrUiVirtualList* list, uint32_t count);

// No item.
PR_CONSTANT uint32_t kPrUiVirtualListNone = 0xffffffffu;

// The items that a round creates: those from `first` up to `end`, and `held`, an item that holds focus outside them, or
// kPrUiVirtualListNone. The held item's slot comes before the others if it is before `first`, and after them otherwise.
typedef struct PrUiVirtualListWindow {
    uint32_t first;
    uint32_t end;
    uint32_t held;
} PrUiVirtualListWindow;

// Returns the items to create in the round, once the list has `count` items, after the round's keys moved focus among
// them: items that the caller did not splice in or out are added or removed at the end. The list takes up the offset
// that the container's scroller gave it since the last round, and the scrollport of the last layout.
PrUiVirtualListWindow prUiVirtualListWindow(PrUi* ui, PrUiVirtualList* list, uint32_t count);

// Creates the element of `item` with `builder`, keyed by `key`, which is not zero and identifies the item among the
// list's items as items are added and removed around it, opens it and returns it. The caller styles the element and
// creates the item's content in it. The element keeps its identity as it moves to the held item's holder and back
// (prUiMovableElement). The list measures it as the last layout gave it, and asks for another round while an item that
// it creates has not been measured, so that a frame shows the items at their sizes.
PrLayoutNode prUiVirtualListItem(PrUiBuilder* builder, PrUiVirtualList* list, uint32_t item, PrUiKey key);

// Scrolls the list by the least that brings `item` into the area that the scroll padding leaves of the scrollport, or
// shows its start if it is longer, as keys that move among the items do. The window follows in the next round, which it
// asks for, and the list scrolls again as it learns the sizes of the items around it, until they hold or the user
// scrolls. The item may be one that the round's window is yet to count, as in the list's first round.
void prUiVirtualListReveal(PrUi* ui, PrUiVirtualList* list, uint32_t item);

// Moves focus to `item`, as the list's keys do: the list reveals it, and focuses it as it creates it, which may be in
// the next round. A tree's key that moves to an item's parent moves this way.
void prUiVirtualListFocus(PrUi* ui, PrUiVirtualList* list, uint32_t item);

// Scrolls the list to its end, where a list that follows its end follows it again, as a transcript does once the user
// sends a message.
void prUiVirtualListScrollToEnd(PrUi* ui, PrUiVirtualList* list);

// Returns true if the list showed its end as the last round placed it, or as the user's scroll since left it.
bool prUiVirtualListAtEnd(const PrUiVirtualList* list);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
