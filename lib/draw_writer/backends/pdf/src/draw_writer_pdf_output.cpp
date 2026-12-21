// The PDF writer's output: the values of the objects that lib/pdf writes the file from, and the operations of content
// streams.

#include "draw_writer/backends/pdf/src/draw_writer_pdf_output.h"

namespace pr_impl {

PrPdfValue pdfNumber(double value, uint32_t decimals) {
    return prPdfValueFromNumber(drawWriterRound(value, decimals));
}

PrPdfValue pdfNumbers(PrPdfBuilder* values, Span<const double> items) {
    prPdfBuilderBeginArray(values);
    for (double item : items)
        prPdfBuilderAdd(values, pdfNumber(item));
    return prPdfBuilderEnd(values);
}

PrPdfValue pdfRect(PrPdfBuilder* values, PrRect r) {
    const double sides[4] = {double(r.left), double(r.top), double(r.right), double(r.bottom)};
    return pdfNumbers(values, sides);
}

PrStringView pdfResourceName(char (&buffer)[kPdfResourceNameMaxBytes], char prefix, uint32_t index) {
    buffer[0] = prefix;
    return PrStringView{buffer, 1 + prU64Format(index, buffer + 1, 10)};
}

void pdfWriteDictionary(PdfWriter& p, PrPdfReference object) {
    PrPdfValue value = prPdfBuilderEnd(p.values);
    prPdfWriterWriteObject(p.file, object, &value);
    prPdfBuilderClear(p.values);
}

void pdfWriteStream(PdfWriter& p, PrPdfReference object, PrByteView data) {
    PrPdfValue dictionary = prPdfBuilderEnd(p.values);
    prPdfWriterWriteStream(p.file, object, &dictionary, data);
    prPdfBuilderClear(p.values);
}

void pdfOperand(PrTextBuffer& out, double value, uint32_t decimals) {
    prPdfContentWriteNumber(&out, drawWriterRound(value, decimals));
}

void pdfOperation(PrTextBuffer& out, PrPdfOperator op) {
    prPdfContentWriteOperator(&out, op);
}

void pdfResource(PrTextBuffer& out, char prefix, uint32_t index) {
    char buffer[kPdfResourceNameMaxBytes];
    prPdfContentWriteName(&out, pdfResourceName(buffer, prefix, index));
}

void pdfMatrix(PrTextBuffer& out, PrAffine2 t) {
    const float values[6] = {t.a, t.b, t.c, t.d, t.e, t.f};
    for (float value : values)
        pdfOperand(out, double(value));
}

PrAffine2 pdfWrittenMatrix(PrAffine2 t) {
    return PrAffine2{
        float(drawWriterRound(double(t.a), 4)), float(drawWriterRound(double(t.b), 4)),
        float(drawWriterRound(double(t.c), 4)), float(drawWriterRound(double(t.d), 4)),
        float(drawWriterRound(double(t.e), 4)), float(drawWriterRound(double(t.f), 4)),
    };
}

PrRect pdfPageRect(const PdfWrittenPage& page, PrRect r) {
    double height = double(page.extent.y);
    return PrRect{
        float(double(r.left) * kPdfPointsPerPx), float((height - double(r.bottom)) * kPdfPointsPerPx),
        float(double(r.right) * kPdfPointsPerPx), float((height - double(r.top)) * kPdfPointsPerPx),
    };
}

} // namespace pr_impl
