// The text of a PDF's pages (ISO 32000-2, 9.10 and 14.8): what each page shows, as lines in reading order, and the
// geometry of that text (pr/text_geometry.h), which selects, hit tests, highlights and copies it.
//
// A page's text is the characters that its content shows (pr/pdf_draw.h), each with its Unicode text: the font's
// ToUnicode CMap, else its encoding's glyph names or its character collection, or the replacement text of a marked-
// content sequence (14.9.4) for all of the characters that the sequence shows. Characters are grouped into lines, words
// and blocks as pdfminer.six's layout analysis groups them, with its default parameters, in each line's own direction,
// so that rotated lines and vertical writing group as horizontal lines do. A gap between two characters of a line that
// is wider than a tenth of a character is a word space, which the text holds where the content shows none.
//
// Reading order: in a tagged PDF (14.8), the order of the structure tree's marked-content references, depth first, with
// what no element holds after it in the order shown. Otherwise, the order of pdfminer.six's hierarchical grouping of
// blocks, which reads the columns of a page one after another. A line's characters are in the order of their text:
// right-to-left text that the content shows from left to right is read from right to left.
//
// Each line is a node of the geometry, which numbers it by its page and its place in the page's order, so that nodes
// order as their numbers do. The geometry's space is the document's pages stacked downward, each in its own space
// (prPdfPageTransform) from its origin (prPdfTextPageOrigin). Two lines of one block are separated by a line break, and
// two blocks, or two pages, by a paragraph's end.

#pragma once

#include "pr/base.h"
#include "pr/pdf.h"
#include "pr/pdf_document.h"
#include "pr/raw_string.h"
#include "pr/text_geometry.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The text of a document's pages, each read as it is asked for. The text of the pages read most recently is kept, so
// that reading a long document holds no more than a few pages' text; any other page is read again as it is asked for.
// One thread at a time uses it, and the document outlives it.
typedef struct PrPdfText PrPdfText;

// Creates the text of `document`'s pages. Reading a page adds what its content recovers to `diagnostics`, if it is not
// null, which outlives the text.
PrPdfText* prPdfTextCreate(const PrPdfDocument* document, PrPdfDiagnostics* PR_NULLABLE diagnostics);
void prPdfTextDestroy(PrPdfText* PR_NULLABLE text);

// Returns the geometry of the document's text, which reads pages as it is asked about them. It holds nothing of its
// own, and is valid while the text is. The text of a line that it gives stays valid until 64 other pages are read.
PrTextGeometry prPdfTextGeometry(PrPdfText* text);

// Returns where the space of the page at `index` lies in the geometry's: its top left, below the pages before it.
PrVec2 prPdfTextPageOrigin(const PrPdfText* text, uint32_t index);

// Returns the page whose space holds the point `point` of the geometry's space, or of the pages above and below it, the
// nearest.
uint32_t prPdfTextPageAt(const PrPdfText* text, PrVec2 point);

// Returns true if the text of the page at `index` is kept: its content was interpreted, which a question about the
// page's text does, and it is among the pages read most recently.
bool prPdfTextPageIsRead(const PrPdfText* text, uint32_t index);

// Returns the page that shows the line `node` of the geometry.
uint32_t prPdfTextNodePage(uint64_t node);

// Returns the text that the page at `index` shows, in reading order, its lines separated as a copy separates them. The
// caller releases the string.
PrRawString prPdfTextPageString(PrPdfText* text, uint32_t index);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
