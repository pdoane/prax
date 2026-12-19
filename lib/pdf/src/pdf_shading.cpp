// PDF shadings: parsing each type, and the gradients and pixels that paint them.

#include "pdf/src/pdf_shading.h"

#include "pr/assert.h"
#include "pr/float.h"
#include "pr/pdf_file.h"

#include "pdf/src/pdf_document.h"

namespace pr_impl {

namespace {

// The deepest that a gradient's span is halved to place its stops, which bounds the stops at 2^8 + 1.
constexpr uint32_t kMaxSplits = 8;

// How far apart, in 8-bit sRGB, the color at the middle of a span may be from the mix of its ends before it gets a stop
// of its own.
constexpr float kTolerance = 1.0f / 255;

// Returns the color of the shading at its parameter `t`.
PrColor colorAt(const PdfShading& shading, float t, PrColorIntent intent) {
    float values[kPdfFunctionMaxOutputs];
    pdfFunctionEvaluate(*shading.function, &t, values);
    PrColor color = pdfColorToSrgb(*shading.space, values, intent);
    color.a = 1;
    return color;
}

bool close(PrColor a, PrColor b) {
    return prF32Abs(a.r - b.r) <= kTolerance && prF32Abs(a.g - b.g) <= kTolerance && prF32Abs(a.b - b.b) <= kTolerance;
}

PrDrawColorStop stopOf(float offset, PrColor color) {
    return PrDrawColorStop{.offset = offset, .color = prColor16FromColor(color)};
}

// Appends the stops after `s0` up to `s1`, halving the span while its middle differs from the mix of its ends.
void subdivide(const PdfShading& shading, PrColorIntent intent, float s0, PrColor c0, float s1, PrColor c1,
        uint32_t depth, RawArray<PrDrawColorStop>& stops) {
    float t0 = shading.domain[0];
    float t1 = shading.domain[1];
    float middle = (s0 + s1) / 2;
    PrColor cm = colorAt(shading, t0 + middle * (t1 - t0), intent);
    PrColor mix{(c0.r + c1.r) / 2, (c0.g + c1.g) / 2, (c0.b + c1.b) / 2, 1};
    if (depth < kMaxSplits && (!close(cm, mix) || depth < 2)) {
        subdivide(shading, intent, s0, c0, middle, cm, depth + 1, stops);
        subdivide(shading, intent, middle, cm, s1, c1, depth + 1, stops);
        return;
    }
    stops.push(stopOf(s1, c1));
}

} // namespace

const PdfShading* PR_NULLABLE pdfShadingCreate(const PdfColorContext& context, const PrPdfValue& value, Arena& arena) {
    PrPdfFile* file = prPdfDocumentFile(context.document);
    PrPdfValue shading = prPdfFileResolve(file, &value);
    if (shading.kind != PrPdfKind_Dictionary && shading.kind != PrPdfKind_Stream)
        return nullptr;
    PrPdfValue type = pdfDocumentGet(file, shading, "ShadingType");
    if (type.kind != PrPdfKind_Integer || type.integer < 1 || type.integer > 7)
        return nullptr;
    PdfShading* out = arena.allocZeroed<PdfShading>();
    out->type = uint32_t(type.integer);
    const PdfColorSpace* space = pdfColorSpaceCreate(context, pdfDocumentGet(file, shading, "ColorSpace"));
    if (space == nullptr || space->family == PdfColorFamily_Pattern)
        return nullptr;
    out->space = space;
    PrPdfValue function = pdfDocumentGet(file, shading, "Function");
    if (function.kind != PrPdfKind_Null)
        out->function = pdfFunctionCreate(file, function, arena);
    out->hasBackground = pdfDocumentNumbers(file, pdfDocumentGet(file, shading, "Background"), out->background,
        kPdfColorMaxComponents) == space->components;
    out->hasBBox = pdfDocumentRect(file, pdfDocumentGet(file, shading, "BBox"), &out->bbox);
    PrPdfValue extend = pdfDocumentGet(file, shading, "Extend");
    for (uint32_t i = 0; i < 2; ++i) {
        PrPdfValue item = pdfDocumentItem(file, extend, i);
        out->extend[i] = item.kind == PrPdfKind_Boolean && item.boolean;
    }
    out->matrix = prAffine2Identity();
    if (out->type == 1) {
        float domain[4] = {0, 1, 0, 1};
        pdfDocumentNumbers(file, pdfDocumentGet(file, shading, "Domain"), domain, 4);
        for (uint32_t i = 0; i < 4; ++i)
            out->domain[i] = domain[i];
        pdfDocumentMatrix(file, pdfDocumentGet(file, shading, "Matrix"), &out->matrix);
        if (out->function == nullptr || pdfFunctionInputs(*out->function) != 2)
            return nullptr;
    } else if (out->type == 2 || out->type == 3) {
        uint32_t count = out->type == 2 ? 4 : 6;
        if (pdfDocumentNumbers(file, pdfDocumentGet(file, shading, "Coords"), out->coords, count) != count)
            return nullptr;
        out->domain[0] = 0;
        out->domain[1] = 1;
        pdfDocumentNumbers(file, pdfDocumentGet(file, shading, "Domain"), out->domain, 2);
        if (out->function == nullptr || pdfFunctionInputs(*out->function) != 1)
            return nullptr;
    }
    if (out->function != nullptr && pdfFunctionOutputs(*out->function) < space->components)
        return nullptr;
    return out;
}

bool pdfShadingIsDrawn(const PdfShading& shading) {
    return shading.type <= 3;
}

bool pdfShadingBrush(const PdfShading& shading, PrColorIntent intent, RawArray<PrDrawColorStop>& stops, PrDrawBrush* out) {
    PR_ASSERT(shading.type == 2 || shading.type == 3);
    const float* c = shading.coords;
    if (shading.type == 3 && (c[2] < 0 || c[5] < 0 || (c[2] == 0 && c[5] == 0)))
        return false;
    stops.clear();
    PrColor first = colorAt(shading, shading.domain[0], intent);
    PrColor last = colorAt(shading, shading.domain[1], intent);
    // A side that does not extend pads with transparency past a stop of no width.
    if (!shading.extend[0])
        stops.push(stopOf(0, PrColor{0, 0, 0, 0}));
    stops.push(stopOf(0, first));
    subdivide(shading, intent, 0, first, 1, last, 0, stops);
    if (!shading.extend[1])
        stops.push(stopOf(1, PrColor{0, 0, 0, 0}));
    if (shading.type == 2)
        *out = prDrawBrushLinear(PrVec2{c[0], c[1]}, PrVec2{c[2], c[3]}, stops.data, stops.count);
    else
        *out = prDrawBrushRadial(PrVec2{c[0], c[1]}, c[2], PrVec2{c[3], c[4]}, c[5], stops.data, stops.count);
    out->extend = PrDrawExtend_Pad;
    out->interpolationAlpha = PrDrawAlpha_Premultiplied;
    return true;
}

void pdfShadingPixels(const PdfShading& shading, PrColorIntent intent, uint32_t width, uint32_t height, PdfImagePixels* out) {
    PR_ASSERT(shading.type == 1);
    *out = PdfImagePixels{};
    out->width = width;
    out->height = height;
    out->opaque = true;
    out->interpolate = true;
    out->pixels.resize(width * height * 4);
    const float* d = shading.domain;
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            float point[2] = {
                d[0] + (float(x) + 0.5f) / float(width) * (d[1] - d[0]),
                d[2] + (float(y) + 0.5f) / float(height) * (d[3] - d[2]),
            };
            float values[kPdfFunctionMaxOutputs];
            pdfFunctionEvaluate(*shading.function, point, values);
            PrColor color = pdfColorToSrgb(*shading.space, values, intent);
            uint8_t* pixel = out->pixels.data + (size_t(y) * width + x) * 4;
            pixel[0] = uint8_t(prF32Clamp(color.r, 0, 1) * 255 + 0.5f);
            pixel[1] = uint8_t(prF32Clamp(color.g, 0, 1) * 255 + 0.5f);
            pixel[2] = uint8_t(prF32Clamp(color.b, 0, 1) * 255 + 0.5f);
            pixel[3] = 255;
        }
    }
}

PrColor pdfShadingBackground(const PdfShading& shading, PrColorIntent intent) {
    return pdfColorToSrgb(*shading.space, shading.background, intent);
}

} // namespace pr_impl
