// PDF images (ISO 32000-2, 8.9): the samples of an image XObject or an inline image, through its filters, its color
// space and its decode array, with the masks that it names, as pixels that draw lists draw.

#pragma once

#include "pr/base.h"
#include "pr/color_profile.h"
#include "pr/image.h"
#include "pr/pdf.h"
#include "pr/raw_array.h"

#include "pdf/src/pdf_color.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The most pixels that an image decodes to. A larger image is damaged.
constexpr uint64_t kPdfImageMaxPixels = uint64_t(1) << 26;

// What images are decoded with: the color spaces of the content that paints them, the codecs of the filters that are
// image codecs', the diagnostics of the draw, and the rendering intent in effect.
struct PdfImageContext {
    PdfColorContext color;
    const PrImageCodecSet* PR_NULLABLE codec;
    PrPdfDiagnostics* PR_NULLABLE diagnostics;
    PrColorIntent intent;
};

// An image's pixels: 8-bit RGBA, encoded sRGB with straight alpha, by row from the top of the image as its data is. A
// stencil mask's pixels are black, and their alpha is where the mask paints.
struct PdfImagePixels {
    RawArray<uint8_t> pixels;
    uint32_t width;
    uint32_t height;
    bool stencil;               // ImageMask: the pixels' color is the current color's, which the painter supplies
    bool opaque;                // every alpha is one
    bool interpolate;           // the image asks to be interpolated (8.9.5.3)
};

// Decodes `image`, an image XObject's stream or an inline image's stream, which is object `object` or none, into
// `*out`. Applies its color space and decode array, a color key mask or a stencil mask in /Mask, and a soft mask in
// /SMask. A mask of another size than the image's is sampled at the finer of the two sizes along each axis. Data that
// is short reads as zeros. Returns false, with a diagnostic, for an image whose entries are missing or damaged, or
// whose image codec's data does not decode.
bool pdfImageDecode(const PdfImageContext& context, const PrPdfValue& image, PrPdfReference object, PdfImagePixels* out);

// Frees the pixels.
void pdfImagePixelsReset(PdfImagePixels& pixels);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
