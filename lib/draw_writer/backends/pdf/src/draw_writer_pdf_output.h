// The PDF writer's output: the values of the objects that lib/pdf writes the file from, and the operations of content
// streams.

#pragma once

#include "pr/integer.h"
#include "pr/pdf_content.h"
#include "pr/span.h"

#include "draw_writer/backends/pdf/src/draw_writer_pdf_writer.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns a number at `decimals` places, as drawWriterRound rounds it.
PrPdfValue pdfNumber(double value, uint32_t decimals = 4);

// Returns an array of numbers, each at four places, and a rect as an array of its left, top, right and bottom.
PrPdfValue pdfNumbers(PrPdfBuilder* values, Span<const double> items);
PrPdfValue pdfRect(PrPdfBuilder* values, PrRect r);

// The most bytes of a resource's name: a letter and the digits of its index.
constexpr uint32_t kPdfResourceNameMaxBytes = 1 + kPrU64TextMaxBytes;

// Returns the name in the shared resources of resource `index` of the kind that `prefix` names: F for a font, I for an
// image, X for a form, G for a graphics state and P for a pattern.
PrStringView pdfResourceName(char (&buffer)[kPdfResourceNameMaxBytes], char prefix, uint32_t index);

// Writes the dictionary that the builder has open as object `object`, and clears the builder.
void pdfWriteDictionary(PdfWriter& p, PrPdfReference object);

// Writes a stream of `data` with the entries of the dictionary that the builder has open, compressed if the writer has
// a codec, as object `object`, and clears the builder.
void pdfWriteStream(PdfWriter& p, PrPdfReference object, PrByteView data);

// Appends a number operand at `decimals` places, as drawWriterRound rounds it, and an operator.
void pdfOperand(PrTextBuffer& out, double value, uint32_t decimals = 4);
void pdfOperation(PrTextBuffer& out, PrPdfOperator op);

// Appends the name of a resource, as pdfResourceName names it.
void pdfResource(PrTextBuffer& out, char prefix, uint32_t index);

// Appends a matrix's six entries as operands.
void pdfMatrix(PrTextBuffer& out, PrAffine2 t);

// Returns the matrix with each of its entries as pdfMatrix writes it.
PrAffine2 pdfWrittenMatrix(PrAffine2 t);

// Returns a rect of page px in the page's default space, in points with y up.
PrRect pdfPageRect(const PdfWrittenPage& page, PrRect r);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
