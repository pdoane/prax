// The annotations of a document's pages (pr/pdf_annotation.h) as the document keeps them, and the appearance that each
// draws (ISO 32000-2, 12.5.5): its normal appearance, in the state that AS names, or one made for it as viewers make
// one (pdf/src/pdf_appearance.h).

#pragma once

#include "pr/base.h"
#include "pr/pdf.h"
#include "pr/pdf_annotation.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct PdfDocument;

// What an annotation draws: a form XObject, its own or one made for it, or none.
struct PdfAppearance {
    PrPdfValue form;                // a stream, or null for nothing
    uint32_t object;                // the form's object, or none for a direct form or one made
    bool made;                      // made for the annotation, in the page's default user space, which it draws in as
                                    // it is rather than fitted to the annotation's rectangle
};

// The annotations of a page, and the appearance of each, found the first time that it is drawn.
struct PdfPageAnnotations {
    PrPdfAnnotation* annotations;
    PdfAppearance* appearances;
    bool* found;
    uint32_t count;
};

// Returns the annotations of the page at `index`, read the first time that they are asked for.
const PdfPageAnnotations& pdfDocumentAnnotations(const PdfDocument& document, uint32_t index);

// Returns the appearance of the annotation at `annotation` of the page at `index`, found the first time that it is
// asked for: an annotation's normal appearance (AP's N), or the stream of the state that AS names of a dictionary of
// them, as it is; or one made for it where it has none, or for a text or choice field where the form's NeedAppearances
// asks for appearances to be made (12.7.3). An annotation whose appearance is a dictionary of states, of which AS names
// none, draws nothing. Adds what is damaged to `diagnostics`.
PdfAppearance pdfAnnotationAppearance(const PdfDocument& document, uint32_t index, uint32_t annotation,
    PrPdfDiagnostics* PR_NULLABLE diagnostics);

// Frees what the document keeps of its pages' annotations.
void pdfDocumentAnnotationsReset(PdfDocument& document);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
