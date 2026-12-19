// What the interpreter of content streams (pr/pdf_draw.h) tells the rest of lib/pdf besides what it draws: the
// characters that a page shows, for its text (pr/pdf_text.h).

#pragma once

#include "pr/base.h"
#include "pr/geom.h"
#include "pr/pdf.h"
#include "pr/pdf_document.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A character that a page shows, in the page's space (prPdfPageTransform). Its advance runs from `start` to `end`, on
// its baseline, or in vertical writing on the line through its vertical origin; `over` and `under` reach from there to
// the edges of its em box across the advance. Its text is bytes [textStart, textStart + textSize) of the page's text,
// which is empty for a character whose code maps to none, and for each but the first character of a sequence whose
// replacement text stands for them all (ISO 32000-2, 14.9.4).
struct PdfShownChar {
    PrVec2 start;
    PrVec2 end;
    PrVec2 over;
    PrVec2 under;
    uint64_t mark;                  // the innermost marked-content sequence with an MCID (prPdfMarkKey), or zero
    uint32_t textStart;
    uint32_t textSize;
};

// The characters that a page shows, in the order that its content shows them, and their text, as UTF-8.
struct PdfShownText {
    RawArray<PdfShownChar> chars;
    PrRawString text;
};

// Interprets the content of the page at `index`, and adds the characters that it shows to `out`: those of every render
// mode, invisible ones too, but not those of optional content that is hidden, nor those that soft masks, patterns and
// Type 3 glyph procedures show, which are not the page's text. Adds what the interpreter recovers to `diagnostics`.
void pdfPageShowText(const PrPdfDocument* document, uint32_t index, PrPdfDiagnostics* PR_NULLABLE diagnostics,
    PdfShownText* out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
