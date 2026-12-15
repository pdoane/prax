// The structure tree of a tagged PDF (ISO 32000-2, 14.7), read once from the tree's dictionaries alone, without the
// pages' content: its elements, in the order of a depth-first walk, and what each holds, in order. The reading order of
// the pages' text (pr/pdf_text.h) and the document's semantics (pr/pdf_semantics.h) both come from this one reading, so
// that they agree on the order of the content.

#pragma once

#include "pr/base.h"
#include "pr/pdf.h"
#include "pr/pdf_document.h"
#include "pr/raw_array.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// What an element holds (ISO 32000-2, 14.7.5): an element; a marked-content sequence, by its key (prPdfMarkKey), on a
// page; or an object, as an annotation, on a page.
enum {
    PdfStructKidKind_Element,
    PdfStructKidKind_Content,
    PdfStructKidKind_Object,
};
typedef uint8_t PdfStructKidKind;

// A kid of an element, of one of those kinds.
struct PdfStructKid {
    PdfStructKidKind kind;
    uint32_t element;                   // for an element: its index
    uint32_t page;                      // for content and objects: the page's index, or kPrPdfPageNone
    uint64_t key;                       // for content: its key
    PrPdfReference object;              // for an object: the object
};

// An element: its dictionary, resolved, its parent, or kPdfStructNone for the elements that the root holds, and its
// kids [firstKid, firstKid + kidCount) of the structure's kids. `page` is the page that its Pg names, or the nearest
// ancestor's, which content without a page of its own is on.
struct PdfStructElement {
    PrPdfReference object;              // number kPrPdfObjectNone for a direct dictionary
    PrPdfValue dictionary;
    uint32_t parent;
    uint32_t page;
    uint32_t firstKid;
    uint32_t kidCount;
};

// Where a marked-content sequence stands in reading order: its key, its place among the sequences that the tree holds,
// and the element that holds it. The first reference to a sequence places it.
struct PdfStructMark {
    uint64_t key;
    uint32_t order;
    uint32_t element;
};

// The index of no element.
constexpr uint32_t kPdfStructNone = ~0u;

// A document's structure tree. A document without a structure tree root, or whose root holds nothing, is not tagged,
// and its structure is empty.
struct PdfStructure {
    PrPdfValue root;                    // the structure tree root, resolved, or null
    RawArray<PdfStructElement> elements;
    RawArray<PdfStructKid> kids;
    RawArray<uint32_t> rootKids;        // the elements that the root holds, in order
    RawArray<PdfStructMark> marks;      // by key
};

// Reads the document's structure tree into `out`. An element that the walk reaches again, or that nests deeper than the
// walk goes, is left out, so that a damaged tree still reads.
void pdfStructureRead(const PrPdfDocument* document, PdfStructure* out);
void pdfStructureReset(PdfStructure* structure);

// Returns the reading order's entry of the sequence `key`, or null if the structure tree does not hold it.
const PdfStructMark* PR_NULLABLE pdfStructureMark(const PdfStructure& structure, uint64_t key);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
