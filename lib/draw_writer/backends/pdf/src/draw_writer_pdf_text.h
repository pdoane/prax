// The PDF writer's text: glyph runs shown in subsets of their fonts, compact text objects, and the maps of glyphs back
// to characters.

#pragma once

#include "draw_writer/backends/pdf/src/draw_writer_pdf_writer.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The format's hook for glyph runs.
void pdfGlyphs(void* PR_NULLABLE context, const PrFontGlyphRun* run, PrAffine2 transform,
    const PrDrawStroke* PR_NULLABLE stroke, const PrDrawTranslatePaint* paint);

// Writes the document's fonts: each font's subset, widths and map back to characters.
void pdfWriteFonts(PdfWriter& p);

// Frees what the document's fonts hold.
void pdfResetFonts(PdfWriter& p);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
