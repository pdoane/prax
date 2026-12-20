// Virtual lists: the items of a list that its client lays out only near what its scroll container shows, as a text view
// lays out the rows of the lines in view. The list knows each item's size along its axis, and where the container is
// scrolled to in the whole list, so that the client lays out a window of items there (prLayoutNodeSetVirtualScroll).
//
// A size is estimated until a layout measures the item: an estimate costs little enough to make for every item, and
// only the items that a client lays out are measured. Sizes are in px, as floats, and their sums are doubles, so that a
// list of millions of items has room to add up.
//
// The scroll position is an item and how far into it the scrollport starts, so that what the scrollport shows stays
// where it is as the sizes of the items before it are found or change, and as items are added and removed around it.
// Lookups walk the list from the last that was read, so reading nearby items in turn costs little.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The sizes of a list's items along its axis, and its scroll position among them.
typedef struct PrLayoutVirtualList PrLayoutVirtualList;

// Returns the size of `item` along the list's axis, in px.
typedef float (*PrLayoutVirtualListSizeFn)(void* PR_NULLABLE context, uint32_t item);

// Creates a list of no items, scrolled to its start, which estimates the size of each item that it gains by `estimate`.
PrLayoutVirtualList* prLayoutVirtualListCreate(PrLayoutVirtualListSizeFn estimate, void* PR_NULLABLE context);
void prLayoutVirtualListDestroy(PrLayoutVirtualList* PR_NULLABLE list);

// Estimates the size of each item that the list gains from now on by `estimate`, as a client whose model moves gives
// the list its new address. The items that the list has keep their sizes.
void prLayoutVirtualListSetEstimate(PrLayoutVirtualList* list, PrLayoutVirtualListSizeFn estimate, void* PR_NULLABLE context);

// ---------------------------------------------------------------------------------------------------------------------
// Items

// Gives the list `count` items, each estimated again. The scroll position stays at its item, or at the last item if
// that is gone. The cost is proportional to the number of items.
void prLayoutVirtualListReset(PrLayoutVirtualList* list, uint32_t count);

// Replaces the `removed` items at `at` with `added` items, each estimated. A scroll position at an item after those
// removed stays at that item. One at an item removed moves to `at`, as far into it as it was, and one in a list of no
// items is at the least offset. The cost is proportional to the number of items removed and added.
void prLayoutVirtualListSplice(PrLayoutVirtualList* list, uint32_t at, uint32_t removed, uint32_t added);

// Sets the size of `item`, as a layout measured it, and returns true if it differs by more than 0.01px from what it
// was.
bool prLayoutVirtualListSetSize(PrLayoutVirtualList* list, uint32_t item, float size);

// Returns the number of items.
uint32_t prLayoutVirtualListCount(const PrLayoutVirtualList* list);

// Returns the size of `item`.
float prLayoutVirtualListItemSize(PrLayoutVirtualList* list, uint32_t item);

// Returns where `item` starts along the list, which for the count of items is the length of the list.
double prLayoutVirtualListStart(PrLayoutVirtualList* list, uint32_t item);
double prLayoutVirtualListLength(const PrLayoutVirtualList* list);

// Returns the item at `offset` along the list: the first if it is before the list, and the last if it is past it, or
// zero for a list of no items.
uint32_t prLayoutVirtualListItemAt(PrLayoutVirtualList* list, double offset);

// ---------------------------------------------------------------------------------------------------------------------
// Scrolling

// The scrollport along the list's axis, and the room that its scroll container's content has before the first item and
// after the last, as a header and a footer around the items take, in px. Offsets are from the start of the first item,
// so the least offset is less than zero by the room before it.
typedef struct PrLayoutVirtualListPort {
    double size;
    double before;
    double after;
} PrLayoutVirtualListPort;

// Sets the list's scrollport, which the range of scroll offsets and the window take. A list at its least offset stays
// there as the room before its first item changes.
void prLayoutVirtualListSetPort(PrLayoutVirtualList* list, PrLayoutVirtualListPort port);

// Returns the scroll offset, as the scroll position places it. It may be past the greatest offset after the list
// shrinks, until the client scrolls again.
double prLayoutVirtualListOffset(PrLayoutVirtualList* list);

// Scrolls to `offset`, kept within the range of offsets: from the room before the first item, short of it, to the end
// of the room after the last, less the scrollport.
void prLayoutVirtualListScrollTo(PrLayoutVirtualList* list, double offset);

// Scrolls by the least that brings the span from `start` to `end` along the list into the scrollport. A span longer
// than the scrollport shows from its start.
void prLayoutVirtualListReveal(PrLayoutVirtualList* list, double start, double end);

// The items that a client lays out, from `first` up to `end`.
typedef struct PrLayoutVirtualListWindow {
    uint32_t first;
    uint32_t end;
} PrLayoutVirtualListWindow;

// Returns the items that reach into the scrollport at the scroll offset, or within `overscan` px before or after it.
PrLayoutVirtualListWindow prLayoutVirtualListWindow(PrLayoutVirtualList* list, double overscan);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
