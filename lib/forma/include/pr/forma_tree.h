// Forma's tree: items in a hierarchy whose branches open and close, as the folders and files of a project.
//
// A tree nests each item's children in it, as the caller creates them. A flattened tree takes the items that show in
// their order, each with its depth. One that virtualizes holds items past counting, as a large repository's: it creates
// only those near what it shows (prFormaVirtualList).

#pragma once

#include "pr/forma.h"
#include "pr/icon.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A tree: its key, and its name.
typedef struct PrFormaTree {
    PrUiKey key;
    PrStringView name;
} PrFormaTree;

// Creates a tree, and returns it. The caller creates its items in it (prFormaTreeItem). Tab reaches the tree once, at
// its selected item, or else the item that last had focus, or else its first. Up and Down move between the items that
// show, and Home and End to the first and the last. The arrow toward the end of the line opens a closed item, and the
// arrow toward the start closes an open item and moves to the parent of another.
PrLayoutNode prFormaTree(PrUiBuilder* builder, PrLayoutNode parent, PrFormaTree tree);

// An action of a tree's item, a button of its icon at the item's end: its icon, and its name, which its tooltip shows.
typedef struct PrFormaTreeAction {
    PrIconKind icon;
    PrStringView name;
} PrFormaTreeAction;

// The most actions that an item has.
enum { kPrFormaMaxTreeActions = 4 };

// The index that prFormaTreeItemActed returns for none.
PR_CONSTANT uint32_t kPrFormaTreeActionNone = UINT32_MAX;

// An item of a tree: its key, its label, the icon before its label, or none, its detail, muted text after the label
// that gives up its room before the label does, as the folder of a file, a mark, an icon before its badge, its badge,
// text at its end, as a count or a state, and the badge's tone, whether it is open, bound to the caller's state, or
// null for an item with no children, whether it is selected, which the caller decides, whether it is the current one of
// what the tree holds, as the branch that is checked out, which its label's weight shows, whether it is a heading over
// a part of the tree, in small muted text, whether it is disabled, and its actions.
typedef struct PrFormaTreeItem {
    PrUiKey key;
    PrStringView label;
    PrIconKind icon;
    PrStringView detail;
    PrIconKind mark;
    PrStringView badge;
    PrFormaTone badgeTone;
    bool* PR_NULLABLE open;
    bool selected;
    bool current;
    bool heading;
    bool disabled;
    const PrFormaTreeAction* PR_NULLABLE actions;
    uint32_t actionCount;
} PrFormaTreeItem;

// Creates an item of `parent`, a tree or an open item, indented by its depth, and returns it. An item with an open
// state has children, which the caller creates in it while it is open, and a chevron before its label, whose press
// opens and closes it. A press on the item, Enter and Space activate it (prFormaActivated), which the caller takes as
// choosing it, as it selects the item or opens what it shows.
PrLayoutNode prFormaTreeItem(PrUiBuilder* builder, PrLayoutNode parent, PrFormaTreeItem item);

// Returns the index of the action of `item`, an item of either kind of tree, that was activated in the current round,
// or kPrFormaTreeActionNone for none. That does not activate the item. The buttons show while the pointer or the focus
// is on the item. Tab does not reach them, so the caller offers what they do to the keyboard another way.
uint32_t prFormaTreeItemActed(PrUiBuilder* builder, PrLayoutNode item);

// A flattened tree: its key, its name, whether it virtualizes, and for one that does, about how tall each item is, or 0
// for a small control's height.
typedef struct PrFormaFlatTree {
    PrUiKey key;
    PrStringView name;
    bool virtualized;
    float rowSize;                  // px
} PrFormaFlatTree;

// Creates a flattened tree, which scrolls its items as a list does (prFormaList), and returns it. The caller creates
// its items, or the items of the window of one that virtualizes. Its keys are a tree's, and in one that virtualizes,
// the page keys also move by what it shows, and the keys move to items that it has not created as well.
PrLayoutNode prFormaFlatTree(PrUiBuilder* builder, PrLayoutNode parent, PrFormaFlatTree tree);

// An item of a flattened tree: its key, which is not zero, its index among the items that show, the index of its
// parent, or kPrUiVirtualListNone for an item at the top, which a tree that virtualizes moves focus to, as it may not
// have created it, its depth, from 0 at the top, and what an item of a tree has.
typedef struct PrFormaFlatTreeItem {
    PrUiKey key;
    uint32_t index;
    uint32_t parent;
    uint32_t depth;
    PrStringView label;
    PrIconKind icon;
    PrStringView detail;
    PrIconKind mark;
    PrStringView badge;
    PrFormaTone badgeTone;
    bool* PR_NULLABLE open;
    bool selected;
    bool current;
    bool heading;
    bool disabled;
    const PrFormaTreeAction* PR_NULLABLE actions;
    uint32_t actionCount;
} PrFormaFlatTreeItem;

// Creates an item of `tree`, as prFormaTreeItem does. The items after an open item that are deeper than it are its
// children: as an item opens or closes, the caller lists its children after it or takes them out, and in a tree that
// virtualizes, splices them in or out of its list (prUiVirtualListSplice).
PrLayoutNode prFormaFlatTreeItem(PrUiBuilder* builder, PrLayoutNode tree, PrFormaFlatTreeItem item);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
