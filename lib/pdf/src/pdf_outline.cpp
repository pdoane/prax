// The document outline (pr/pdf_outline.h).

#include "pr/pdf_outline.h"

#include "pr/raw_string.h"
#include "pr/sort.h"

#include "pdf/src/pdf_document.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

namespace {

// A walk of the outline's items: the document, the objects that it visited, by number, and the text of the title that
// it decodes.
struct Walk {
    const PdfDocument& document;
    RawArray<uint8_t> visited;
    PrRawString decoded;
};

// Returns true if the walk visited object `number` before, and marks it visited.
bool visit(Walk& walk, uint32_t number) {
    if (number >= walk.visited.count) {
        uint32_t from = walk.visited.count;
        walk.visited.resize(number + number / 2 + 16);
        for (uint32_t i = from; i < walk.visited.count; ++i)
            walk.visited.data[i] = 0;
    }
    if (walk.visited.data[number] != 0)
        return true;
    walk.visited.data[number] = 1;
    return false;
}

// Appends the item `first` and its siblings, each followed by its subtree, as children of the item `parent`.
void appendItems(Walk& walk, const PrPdfValue& first, uint32_t parent, uint32_t depth) {
    const PdfDocument& document = walk.document;
    PrPdfFile* file = document.file;
    const PrPdfValue* next = &first;
    PrPdfValue holder{};
    while (next != nullptr && document.outline.count < kPrPdfOutlineMaxItems && depth < kPdfDocumentMaxDepth) {
        if (next->kind != PrPdfKind_Reference || visit(walk, next->reference.number))
            return;
        holder = prPdfFileResolve(file, next);
        if (holder.kind != PrPdfKind_Dictionary)
            return;
        PrPdfOutlineItem item{.parent = parent, .depth = depth};
        PrPdfValue title = pdfDocumentGet(file, holder, "Title");
        if (title.kind == PrPdfKind_String) {
            prRawStringClear(&walk.decoded);
            PrStringView text = prPdfTextDecode(prPdfValueString(&title), &walk.decoded);
            item.title = PrStringView{document.outlineArena.copy(text.data, uint32_t(text.size)), text.size};
        }
        prPdfDocumentAction(static_cast<const PrPdfDocument*>(&document), &holder, &item.action);
        PrPdfValue count = pdfDocumentGet(file, holder, "Count");
        item.open = count.kind == PrPdfKind_Integer && count.integer > 0;
        uint32_t index = document.outline.count;
        document.outline.push(item);
        if (const PrPdfValue* kids = prPdfDictionaryFind(&holder, "First"))
            appendItems(walk, *kids, index, depth + 1);
        document.outline.data[index].end = document.outline.count;
        next = prPdfDictionaryFind(&holder, "Next");
    }
}

// Reads the outline, for which the caller holds the lock, and orders the items that lead to pages by their pages.
void readOutline(const PdfDocument& document) {
    document.outlineRead = true;
    PrPdfValue outlines = pdfDocumentGet(document.file, document.catalog, "Outlines");
    const PrPdfValue* first = outlines.kind == PrPdfKind_Dictionary ? prPdfDictionaryFind(&outlines, "First") : nullptr;
    if (first == nullptr)
        return;
    Walk walk{.document = document, .visited = {}, .decoded = prRawStringEmpty()};
    appendItems(walk, *first, kPrPdfOutlineItemNone, 0);
    prRawStringReset(&walk.decoded);
    walk.visited.reset();
    for (uint32_t i = 0; i < document.outline.count; ++i) {
        const PrPdfAction& action = document.outline.data[i].action;
        if (action.type == PrPdfActionType_GoTo && action.destination.page != kPrPdfPageNone)
            document.outlineByPage.push(i);
    }
    const PrPdfOutlineItem* items = document.outline.data;
    stableSortItems(document.outlineByPage.span(), [&](uint32_t a, uint32_t b) {
        return items[a].action.destination.page < items[b].action.destination.page;
    });
}

// Returns the document's outline, read the first time that it is asked for.
const RawArray<PrPdfOutlineItem>& outlineOf(const PdfDocument& document) {
    prMutexLock(&document.outlineLock);
    if (!document.outlineRead)
        readOutline(document);
    prMutexUnlock(&document.outlineLock);
    return document.outline;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

const PrPdfOutlineItem* PR_NULLABLE prPdfDocumentOutline(const PrPdfDocument* document, uint32_t* count) {
    const RawArray<PrPdfOutlineItem>& outline = outlineOf(*document);
    *count = outline.count;
    return outline.count != 0 ? outline.data : nullptr;
}

uint32_t prPdfDocumentOutlineItemAt(const PrPdfDocument* document, uint32_t index) {
    const PrPdfOutlineItem* items = outlineOf(*document).data;
    const RawArray<uint32_t>& byPage = document->outlineByPage;
    // The first of the items that lead to the page or past it.
    uint32_t low = 0;
    uint32_t high = byPage.count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        if (items[byPage.data[middle]].action.destination.page < index)
            low = middle + 1;
        else
            high = middle;
    }
    if (low < byPage.count && items[byPage.data[low]].action.destination.page == index)
        return byPage.data[low];
    return low != 0 ? byPage.data[low - 1] : kPrPdfOutlineItemNone;
}

PR_ASSUME_NONNULL_END
