// What the chrome shows to navigate a PDF that a tab views: the rows of its outline as the reader opens and closes its
// items, the row of the section that the current page is in, and the page that the page field names.

#pragma once

#include "pr/array.h"
#include "pr/base.h"
#include "pr/kit_collection.h"
#include "pr/pdf_document.h"
#include "pr/pdf_outline.h"
#include "pr/string_view.h"

#include <stdint.h>

PR_ASSUME_NONNULL_BEGIN

namespace browser {

using namespace pr;

// The outline of a PDF as a tree view shows it: which of its items are open, and the rows that show, in the outline's
// order, which are the items whose ancestors are all open. The rows are made again only when an item opens or closes,
// at a cost that follows the rows that show and not the items under closed ones. The document must outlive the rows'
// use of it, as the reference to its PDF that the chrome holds keeps it.
struct OutlineRows {
    const PrPdfDocument* PR_NULLABLE document = nullptr;  // the document whose outline this is, or none
    const PrPdfOutlineItem* PR_NULLABLE items = nullptr;
    uint32_t itemCount = 0;
    Array<bool> open;                    // whether each item is open, in the order of `items`
    Array<PrKitTreeItem> rows;           // the rows that show, as the tree view takes them
    Array<uint32_t> rowItems;            // the item that each row shows, in increasing order
};

// Makes `outline` show the outline of `document`, or none, with its items open as the document says
// (PrPdfOutlineItem::open), unless it shows that document's already, which keeps what the reader opened. A document
// with no outline shows no rows.
void outlineRowsShow(OutlineRows& outline, const PrPdfDocument* PR_NULLABLE document);

// Opens or closes the item that row `row` shows, and makes the rows again.
void outlineRowsFold(OutlineRows& outline, uint32_t row, bool open);

// Returns the row that shows `item`, or the row of its outermost closed ancestor, which shows in its place, or
// kPrKitRowNone for kPrPdfOutlineItemNone.
uint32_t outlineRowsItemRow(const OutlineRows& outline, uint32_t item);

// Returns the row of the section that the page at `page` is in (prPdfDocumentOutlineItemAt): the row of its item, or of
// the item's outermost closed ancestor, which shows in its place, or kPrKitRowNone if no item leads to the page or to a
// page before it.
uint32_t outlineRowsSectionRow(const OutlineRows& outline, uint32_t page);

// Returns the index of the page that `text`, which a reader typed in the page field, names: a page number from 1, which
// may have spaces around it. A number past the last page names the last. Returns false for text that is no number, or
// names no page, as 0 does.
bool pageFieldParse(PrStringView text, uint32_t pageCount, uint32_t* index);

} // namespace browser

PR_ASSUME_NONNULL_END
