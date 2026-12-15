// PDF shadings (ISO 32000-2, 8.7.4.5): each type parsed once into an arena, and the paint that draw lists draw it with:
// a gradient brush for axial and radial shadings, and pixels for function-based ones.

#pragma once

#include "pr/arena.h"
#include "pr/base.h"
#include "pr/draw.h"
#include "pr/raw_array.h"

#include "pdf/src/pdf_color.h"
#include "pdf/src/pdf_function.h"
#include "pdf/src/pdf_image.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A shading, in its target space: the space of the content that paints it with sh, or a pattern's space.
struct PdfShading {
    uint32_t type;                                  // ShadingType, 1 to 7
    const PdfColorSpace* space;
    const PdfFunction* PR_NULLABLE function;        // required for types 1 to 3
    float background[kPdfColorMaxComponents];
    bool hasBackground;
    PrRect bbox;                                    // with `left` and `top` the minimum corner
    bool hasBBox;
    float coords[6];                                // axial: x0 y0 x1 y1; radial: x0 y0 r0 x1 y1 r1
    float domain[4];                                // axial and radial: t0 t1; function-based: x0 x1 y0 y1
    bool extend[2];
    PrAffine2 matrix;                               // function-based: the domain's space to the target space
};

// Parses the shading dictionary or stream that `value` is, with the color spaces of `context`, into `arena`. Returns
// null for a shading that is damaged, with no diagnostic.
const PdfShading* PR_NULLABLE pdfShadingCreate(const PdfColorContext& context, const PrPdfValue& value, Arena& arena);

// Returns true if the shading is of a type that is drawn: 1, 2 or 3. Meshes, types 4 to 7, are not drawn yet.
bool pdfShadingIsDrawn(const PdfShading& shading);

// Writes the brush of an axial or a radial shading, in its target space, whose stops it writes to `stops`, which must
// outlive the brush until it is recorded. A side that the shading does not extend is transparent. Returns false for a
// shading that paints nothing, such as a radial one of two empty circles.
bool pdfShadingBrush(const PdfShading& shading, PrColorIntent intent, RawArray<PrDrawColorStop>& stops, PrDrawBrush* out);

// Writes the pixels of a function-based shading over its domain, `width` × `height` of them, with the domain's first
// row of y at the top.
void pdfShadingPixels(const PdfShading& shading, PrColorIntent intent, uint32_t width, uint32_t height, PdfImagePixels* out);

// Returns the color of the shading's background.
PrColor pdfShadingBackground(const PdfShading& shading, PrColorIntent intent);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
