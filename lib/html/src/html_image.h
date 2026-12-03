// SVG images, which the engine draws itself. Every other image is a raster image, which the host's image codecs decode,
// and whose natural size the decode gives.

#pragma once

#include "pr/image.h"
#include "pr/raw_string.h"
#include "pr/string_view.h"
#include "pr/texture.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns true if `bytes` are an SVG image, and writes the natural size that its root element's width and height give.
// Writes zero for a dimension that the image leaves to its containing document.
bool htmlSvgImageSize(PrStringView bytes, uint32_t* width, uint32_t* height);

// Returns true if `bytes` are an SVG image. The engine draws an SVG image itself instead of passing it to the host's
// decoder.
bool htmlImageIsSvg(PrStringView bytes);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
