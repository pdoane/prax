// The document outline (ISO 32000-2, 12.3.3): the bookmarks that a viewer shows beside the pages, a tree of titled
// items, each of which leads where its destination or action does, for a viewer that navigates by them and for
// accessibility, which presents them.
//
// The outline is read whole the first time that it is asked for, and the document keeps it, so that what is returned is
// valid while the document is. The walk follows each item's First and Next, visits each item once, and stops 64 levels
// deep and past kPrPdfOutlineMaxItems items, so that a damaged outline that loops or nests without end is read in part.

#pragma once

#include "pr/base.h"
#include "pr/pdf_annotation.h"
#include "pr/pdf_document.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The absent index of an outline item.
PR_CONSTANT uint32_t kPrPdfOutlineItemNone = 0xffffffffu;

// The most items that an outline is read with.
PR_CONSTANT uint32_t kPrPdfOutlineMaxItems = 1u << 16;

// An item of the outline (Table 151). The items are in the order of the outline's walk, each before its children, so
// that an item's subtree is the items from it to `end`, and its children are the items in that range whose parent it
// is. An item that is open shows its children when the outline first shows (a positive Count).
typedef struct PrPdfOutlineItem {
    PrStringView title;             // Title, as UTF-8
    PrPdfAction action;             // what activating it does: its Dest, or else its A
    uint32_t parent;                // the index of its parent, or kPrPdfOutlineItemNone for a top-level item
    uint32_t end;                   // the index past the last item of its subtree
    uint32_t depth;                 // zero for a top-level item
    bool open;
} PrPdfOutlineItem;

// Returns the items of the document's outline and writes their number to `*count`, or returns null and writes zero if
// the document has no outline, or one with no items.
const PrPdfOutlineItem* PR_NULLABLE prPdfDocumentOutline(const PrPdfDocument* document, uint32_t* count);

// Returns the index of the outline item whose section the page at `index` is in: the first item, in the outline's
// order, that leads to the page, or else the last of the items that lead to the nearest page before it. Returns
// kPrPdfOutlineItemNone if no item leads to the page or to any before it. An item leads to a page if its action goes to
// a destination on the page.
uint32_t prPdfDocumentOutlineItemAt(const PrPdfDocument* document, uint32_t index);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
