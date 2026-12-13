// The SVG image codec: decodes an SVG document (image/svg+xml) to a still image, which lib/svg renders at the
// document's natural size.
//
// The document is processed in secure static mode, as for an img element: it runs no scripts, plays no animations, and
// loads only data: URLs. Raster images in the document are not drawn, because the codec has no texture cache.

#pragma once

#include "pr/base.h"
#include "pr/draw_renderer.h"
#include "pr/font_set.h"
#include "pr/image.h"
#include "pr/text.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// What the codec renders with. Each must outlive the codec.
typedef struct PrImageSvgDesc {
    // The renderer that draws the document into an image's pixels (prDrawRendererRenderPixels), such as the CPU
    // renderer on a memory device.
    PrDrawRenderer* rasterizer;

    // The font families and shaper for text in fonts other than the document's own SVG fonts. Without them, only text
    // in SVG fonts is drawn.
    PrFontSet* PR_NULLABLE fonts;
    PrTextShaper* PR_NULLABLE shaper;

    // Image pixels per CSS pixel of the document. Zero means 1.
    float scale;
} PrImageSvgDesc;

// Creates a codec that decodes SVG documents. An image's extent is the document's natural size in CSS pixels times the
// scale, rounded up. A document with a width and an aspect ratio but no height derives its height from them, and vice
// versa. A document with neither width nor height uses the CSS default object size, 300 by 150, fitted to its aspect
// ratio if it has one. Images are premultiplied 8-bit RGBA in sRGB. The codec decodes one image at a time, on any
// thread.
PrImageCodec* prImageSvgCreate(const PrImageSvgDesc* desc);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
