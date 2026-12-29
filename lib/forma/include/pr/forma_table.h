// Forma's table: rows of values in columns, under a header row that names the columns, as a list of invoices or files.
//
// A table that scrolls keeps its header and footer in view. One that virtualizes also holds rows past counting, as a
// log or a folder of a million files: it creates only the rows of its body near what it shows (prFormaVirtualList). Its
// columns are as wide as the rows that it first lays out ask, a share of its width each, so that they hold as it
// scrolls to other rows.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A table: its key, its name, which says what its rows are, whether it scrolls, whether it virtualizes, which it does
// as it scrolls, and for one that does, about how tall each row of its body is, or 0 for a row of text.
typedef struct PrFormaTable {
    PrUiKey key;
    PrStringView name;
    bool scrolls;
    bool virtualized;
    float rowSize;                  // px
} PrFormaTable;

// Creates a table as wide as its parent, whose columns are as wide as their content asks, and returns it. The caller
// creates its header, its body and its footer in it, in that order, each as it needs. A table that scrolls is as tall
// as its parent, and scrolls its body under its header and over its footer, which stick to its edges. Tab reaches it
// while it scrolls, and the keys that scroll scroll it. The caller of one that virtualizes creates the rows of its
// body's window.
PrLayoutNode prFormaTable(PrUiBuilder* builder, PrLayoutNode parent, PrFormaTable table);

// Creates the group of `table`'s header rows, the body's rows or its footer rows, and returns it.
PrLayoutNode prFormaTableHeader(PrUiBuilder* builder, PrLayoutNode table);
PrLayoutNode prFormaTableBody(PrUiBuilder* builder, PrLayoutNode table);
PrLayoutNode prFormaTableFooter(PrUiBuilder* builder, PrLayoutNode table);

// A row: its key, which is not zero in the body of a table that virtualizes, its index among the rows of such a body,
// whether it is one of rows that the user selects, as by a checkbox in each, and whether it is selected, which its
// background says.
typedef struct PrFormaTableRow {
    PrUiKey key;
    uint32_t index;
    bool selectable;
    bool selected;
} PrFormaTableRow;

// Creates a row of `group`, which lights up under the pointer.
PrLayoutNode prFormaTableRow(PrUiBuilder* builder, PrLayoutNode group, PrFormaTableRow row);

// The order that a column is sorted by: not at all, rising or falling by its values.
enum {
    PrFormaSort_None,
    PrFormaSort_Ascending,
    PrFormaSort_Descending,
};
typedef uint8_t PrFormaSort;

// A header cell: its label, which names its column, or empty for a header cell that the caller fills, the side of its
// column that its label lies at, whether its column sorts, and the order that it is sorted by.
typedef struct PrFormaTableHead {
    PrUiKey key;
    PrStringView label;
    PrFormaAlign align;
    bool sortable;
    PrFormaSort sort;
} PrFormaTableHead;

// Creates a header cell of `row`. The header cell of a column that sorts is a button, which shows the order, and which
// the caller sorts the column by when it is activated (prFormaActivated). It declares the order.
PrLayoutNode prFormaTableHead(PrUiBuilder* builder, PrLayoutNode row, PrFormaTableHead head);

// A cell: its text, or empty for a cell that the caller fills, the side that its content lies at, whether it holds a
// number, whose figures line up with those of the column's other numbers, and the number of columns that it spans, or 0
// for one.
typedef struct PrFormaTableCell {
    PrUiKey key;
    PrStringView text;
    PrFormaAlign align;
    bool numeric;
    uint32_t span;
} PrFormaTableCell;

// Creates a cell of `row`, and returns it.
PrLayoutNode prFormaTableCell(PrUiBuilder* builder, PrLayoutNode row, PrFormaTableCell cell);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
