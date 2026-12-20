// What the chrome shows to navigate a PDF that a tab views.

#include "apps/browser/pdf_navigation.h"

#include "pr/search.h"
#include "pr/span.h"

namespace browser {

namespace {

// Makes the rows again: each item that shows, skipping the subtree of each closed one.
void flatten(OutlineRows& outline) {
    outline.rows.clear();
    outline.rowItems.clear();
    for (uint32_t i = 0; i < outline.itemCount;) {
        const PrPdfOutlineItem& item = outline.items[i];
        bool parent = item.end > i + 1;
        outline.rows.push(PrKitTreeItem{.depth = item.depth, .hasChildren = parent, .open = parent && outline.open[i]});
        outline.rowItems.push(i);
        i = outline.open[i] ? i + 1 : item.end;
    }
}

// Returns the row that shows `item`, or kPrKitRowNone if it does not show.
uint32_t rowOf(const OutlineRows& outline, uint32_t item) {
    Span<const uint32_t> rows(outline.rowItems.data(), outline.rowItems.count());
    uint32_t row = lowerBound(rows, item);
    return row < rows.count() && rows[row] == item ? row : kPrKitRowNone;
}

} // namespace

void outlineRowsShow(OutlineRows& outline, const PrPdfDocument* PR_NULLABLE document) {
    if (outline.document == document)
        return;
    outline.document = document;
    outline.items = nullptr;
    outline.itemCount = 0;
    if (document != nullptr)
        outline.items = prPdfDocumentOutline(document, &outline.itemCount);
    outline.open.resize(outline.itemCount);
    for (uint32_t i = 0; i < outline.itemCount; ++i)
        outline.open[i] = outline.items[i].open;
    flatten(outline);
}

void outlineRowsFold(OutlineRows& outline, uint32_t row, bool open) {
    if (row >= outline.rowItems.count())
        return;
    uint32_t item = outline.rowItems[row];
    if (outline.open[item] == open)
        return;
    outline.open[item] = open;
    flatten(outline);
}

uint32_t outlineRowsItemRow(const OutlineRows& outline, uint32_t item) {
    if (item >= outline.itemCount)
        return kPrKitRowNone;
    // The outermost closed ancestor hides the item, and shows in its place.
    uint32_t shown = item;
    for (uint32_t parent = outline.items[item].parent; parent != kPrPdfOutlineItemNone;
            parent = outline.items[parent].parent) {
        if (!outline.open[parent])
            shown = parent;
    }
    return rowOf(outline, shown);
}

uint32_t outlineRowsSectionRow(const OutlineRows& outline, uint32_t page) {
    if (outline.document == nullptr || outline.itemCount == 0)
        return kPrKitRowNone;
    return outlineRowsItemRow(outline, prPdfDocumentOutlineItemAt(outline.document, page));
}

bool pageFieldParse(PrStringView text, uint32_t pageCount, uint32_t* index) {
    size_t at = 0;
    while (at < text.size && text.data[at] == ' ')
        ++at;
    uint64_t number = 0;
    size_t digits = 0;
    for (; at < text.size && text.data[at] >= '0' && text.data[at] <= '9'; ++at, ++digits) {
        if (number <= UINT32_MAX)
            number = number * 10 + uint64_t(text.data[at] - '0');
    }
    while (at < text.size && text.data[at] == ' ')
        ++at;
    if (digits == 0 || at != text.size || number == 0 || pageCount == 0)
        return false;
    *index = uint32_t(number < pageCount ? number - 1 : pageCount - 1);
    return true;
}

} // namespace browser
