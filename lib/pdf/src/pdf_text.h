// What the text of a PDF's pages (pr/pdf_text.h) tells the rest of lib/pdf: each page's lines, and the runs of each
// marked-content sequence's text, which the document's semantics (pr/pdf_semantics.h) reads, and the structure tree
// that orders a tagged page's text, which the semantics maps.

#pragma once

#include "pr/base.h"
#include "pr/geom.h"
#include "pr/pdf.h"
#include "pr/pdf_document.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/text_geometry.h"
#include "pr/vec.h"

#include "pdf/src/pdf_structure.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A line of a page's text, a node of the geometry: its bytes of the page's text, its stops of the page's stops, and
// what separates it from the line before it in reading order.
struct PdfTextLine {
    uint32_t textStart;
    uint32_t textSize;
    uint32_t firstStop;
    uint32_t stopCount;
    uint32_t startStop;
    uint32_t endStop;
    PrTextFlow flow;
    PrTextDirection direction;
    PrTextSeparation before;
    PrRect bounds;
};

// A run of a line's text that one marked-content sequence shows: its key (prPdfMarkKey), its line, its bytes of the
// page's text, and where it shows, in the geometry's space.
struct PdfTextRun {
    uint64_t key;
    uint32_t line;
    uint32_t textStart;
    uint32_t textSize;
    PrRect bounds;
};

// A page's text, read the first time that it is asked for, in the geometry's space. Its runs are in reading order, and
// only the text of sequences with an MCID has them.
struct PdfTextPage {
    bool read;
    PrVec2 origin;
    PrVec2 extent;
    PrRawString text;
    RawArray<PrTextLineStop> stops;
    RawArray<PdfTextLine> lines;
    RawArray<PdfTextRun> runs;
};

// How many pages' text a document's text keeps, those read most recently, past which it forgets the least recent.
constexpr uint32_t kPdfTextPagesKept = 64;

// The text of a document's pages, and its structure tree, each read the first time that it is asked for. The text of
// the pages read most recently is kept, and any other page is read again as it is asked for.
struct PdfText {
    const PrPdfDocument* document;
    PrPdfDiagnostics* PR_NULLABLE diagnostics;
    uint32_t pageCount;
    PdfTextPage* pages;
    RawArray<uint32_t> recent;          // the pages whose text is kept, read least recently first
    bool structureRead;
    PdfStructure structure;
};

// Returns the page at `index`, reading its text if it is not kept. The page stays valid until kPdfTextPagesKept other
// pages are read.
const PdfTextPage& pdfTextReadPage(PdfText& text, uint32_t index);

// Returns the document's structure tree, reading it the first time.
const PdfStructure& pdfTextStructure(PdfText& text);

// Returns the node of the geometry that is the line `line` of the page `page`.
uint64_t pdfTextLineNode(uint32_t page, uint32_t line);

} // namespace pr_impl

// The public handle of a document's text.
struct PrPdfText : pr_impl::PdfText {};

PR_ASSUME_NONNULL_END
