// The appearances that are made for annotations that have none (ISO 32000-2, 12.5.5), as viewers make them: pdf.js
// (src/core/annotation.js) and PDFium (core/fpdfdoc/cpdf_annotlist.cpp, cpvt_generateap.cpp), which the choices here
// follow where the specification leaves them open, without their code.
//
// An appearance is made as a form XObject whose content draws in the page's default user space, from the annotation's
// own geometry, and whose bounding box is what it draws: for markup annotations from their colors (C and IC), their
// border (BS, or Border), their opacity (CA), and their points (InkList, L, Vertices, QuadPoints) or rectangle; for
// free text from its default appearance (DA) and Contents; and for a text or choice field's widget from its field's
// value, laid out as variable text (12.7.4.3) in the font of its DA, with its quadding (Q) and its widget's colors
// (MK).

#pragma once

#include "pr/arena.h"
#include "pr/base.h"
#include "pr/pdf.h"
#include "pr/pdf_annotation.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct PdfDocument;

// Returns true if an appearance made for `annotation` replaces its own: a text or choice field's widget, in a form
// whose NeedAppearances asks for its widgets' appearances to be made (12.7.3).
bool pdfAppearanceReplaced(const PdfDocument& document, const PrPdfAnnotation& annotation);

// Makes the appearance of `annotation` in values that `builder` and `arena` hold, which the document keeps: a form
// XObject that draws in the page's default user space. Returns null for an annotation of a type that no appearance is
// made for, or that would draw nothing. Adds what is damaged to `diagnostics`.
PrPdfValue pdfAppearanceMake(const PdfDocument& document, const PrPdfAnnotation& annotation, PrPdfBuilder* builder,
    Arena& arena, PrPdfDiagnostics* PR_NULLABLE diagnostics);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
