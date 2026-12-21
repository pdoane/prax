// The PDF writer's content: the operators of pages and forms, their graphics state, paints, images, layers and soft
// masks, and the marked content that tags them.

#pragma once

#include "draw_writer/backends/pdf/src/draw_writer_pdf_writer.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The format's hooks.
bool pdfBrush(const PrDrawBrush* brush);
void pdfFill(void* PR_NULLABLE context, const PrDrawGeometry* geometry, PrAffine2 transform, const PrDrawTranslatePaint* paint);
void pdfStroke(void* PR_NULLABLE context, const PrDrawGeometry* geometry, const PrDrawStroke* stroke,
    PrAffine2 transform, const PrDrawTranslatePaint* paint);
void pdfImage(void* PR_NULLABLE context, const PrDrawTranslateImage* image, PrRect source, PrRect destination,
    PrAffine2 transform, PrDrawSampling sampling, const PrDrawTranslatePaint* paint);
void pdfPush(void* PR_NULLABLE context, const PrDrawTranslateScope* scope);
void pdfPop(void* PR_NULLABLE context, const PrDrawTranslateScope* scope);

// Returns the stream being written.
PdfContentStream& pdfCurrent(PdfWriter& p);

// Returns the current stream's content, after the text object that it has open, for an operator that a text object may
// not hold (ISO 32000-2, 8.2, figure 9).
PrTextBuffer& pdfContent(PdfWriter& p);

// Saves or restores the graphics state, with the parameters that the writer tracks.
void pdfSave(PdfWriter& p);
void pdfRestore(PdfWriter& p);

// Brackets an operation that paints: in a sequence of the innermost tagged mark, or an artifact's if there is none, of
// a tagged document. The sequence stays open for the operations of the same mark that follow it.
void pdfBeginPainting(PdfWriter& p);

// Closes the stream's marked-content sequence, if it has one open.
void pdfEndSequence(PdfWriter& p);

// Opens a span whose replacement text is `text` (ISO 32000-2, 14.9.4), and closes it.
void pdfBeginActualText(PdfWriter& p, PrStringView text);
void pdfEndActualText(PdfWriter& p);

// Selects the paint as the fill or the stroke color, unless the stream has it selected, and returns its alpha. A text
// object may hold the operators, so the stream's text object stays open.
float pdfSelectPaint(PdfWriter& p, const PrDrawTranslatePaint& paint, PrAffine2 transform, bool stroke);

// Selects the graphics state of the alphas and the blend mode, unless the stream has it selected.
void pdfSelectState(PdfWriter& p, float fill, float stroke, PrDrawBlendMode blendMode);

// Sets a stroke's width, caps, joins and dashes.
void pdfStrokeState(PdfWriter& p, PrTextBuffer& out, const PrDrawStroke* stroke);

// Begins a page's stream, whose content is in px with y down, and ends it, writing its content.
void pdfBeginPage(PdfWriter& p, PdfWrittenPage& page);
void pdfEndPage(PdfWriter& p, PdfWrittenPage& page);

// Returns true if the document is tagged: it has a structure.
bool pdfTagged(const PdfWriter& p);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
