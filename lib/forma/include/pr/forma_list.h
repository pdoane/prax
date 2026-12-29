// Forma's list: rows of one kind of thing that the user moves among and chooses from, as contacts or messages. A list
// that virtualizes holds rows past counting, as it creates only the rows near what it shows (prFormaVirtualList).

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A list: its key, its name, which says what its rows are, whether it virtualizes, and for one that does, about how
// tall each row is, or 0 for a row of a control's height.
typedef struct PrFormaList {
    PrUiKey key;
    PrStringView name;
    bool virtualized;
    float rowSize;                  // px
} PrFormaList;

// Creates a list, and returns it. A list scrolls its rows: it is as tall as they are, up to its parent's height, and
// one that virtualizes is as tall as its parent. The caller creates its rows, or the rows of the window of one that
// virtualizes. Tab reaches the list once, at its selected row, or else the row that last had focus, or else its first.
// Up and Down move between its rows, and Home and End to the first and the last. In a list that virtualizes, the page
// keys move by what it shows, and the keys move to rows that it has not created as well.
PrLayoutNode prFormaList(PrUiBuilder* builder, PrLayoutNode parent, PrFormaList list);

// A row of a list: its key, which is not zero, its index among the list's rows, which a list that virtualizes places it
// by, whether it is selected, which the caller decides, and whether it is disabled.
typedef struct PrFormaListRow {
    PrUiKey key;
    uint32_t index;
    bool selected;
    bool disabled;
} PrFormaListRow;

// Creates a row of `list`, which lights up under the pointer and shows whether it is selected, and returns it. The
// caller creates what it shows in it. A press on the row, Enter and Space activate it (prFormaActivated), which the
// caller takes as choosing it.
PrLayoutNode prFormaListRow(PrUiBuilder* builder, PrLayoutNode list, PrFormaListRow row);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
