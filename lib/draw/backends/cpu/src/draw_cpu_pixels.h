// Pixels for the CPU executor: the formats of its surfaces, the view reader that every stage reads surfaces through,
// and the one compositor, in lanes, of every operator and blend mode.

#pragma once

#include "pr/draw.h"
#include "pr/pixels.h"
#include "pr/vec.h"

#include "draw/backends/cpu/src/draw_cpu_lanes.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Pixels in memory: row `y` holds row `box.top + y` of the space that `box` is in. Their format is Rgba8, Bgra8 or
// RgbaF16 for color, premultiplied extended sRGB; R8 for a clip's coverage; or RF32 for a surface of alpha alone. A
// pixel of one channel reads as black with that alpha. Each row may be read and written `room` pixels from the box's
// left, past its right: the executor pads the rows of its own surfaces to whole chunks, so that a chunk that a span
// ends within loads and stores in place.
struct DrawCpuPixels {
    uint8_t* PR_NULLABLE data;
    size_t stride;
    PrIRect box;
    PrPixelFormat format;
    uint32_t room;
};

// Returns the pixels' row `y`, or their pixel at (x, y), both in the space of their box.
inline uint8_t* drawCpuRow(const DrawCpuPixels& p, int32_t y) {
    return p.data + size_t(y - p.box.top) * p.stride;
}
inline uint8_t* drawCpuPixel(const DrawCpuPixels& p, int32_t x, int32_t y) {
    return drawCpuRow(p, y) + size_t(x - p.box.left) * prPixelFormatSize(p.format);
}

// Returns true if `format` holds 8-bit channels, which lowp loads and stores.
inline bool drawCpuIsLowp(PrPixelFormat format) {
    return format == PrPixelFormat_Rgba8 || format == PrPixelFormat_Bgra8 || format == PrPixelFormat_R8;
}

// Makes the pixels of `box` transparent.
void drawCpuClear(const DrawCpuPixels& p, PrIRect box);

// Replaces each pixel of `box` with an opaque color.
void drawCpuFill(const DrawCpuPixels& p, PrIRect box, const float* rgba);

// Copies the pixels of `box` from `from` into `to`, converting their format.
void drawCpuCopy(const DrawCpuPixels& to, const DrawCpuPixels& from, PrIRect box);

// Writes `count` premultiplied colors of floats, RGBA interleaved, to row `y` of the pixels from `x`, which their box
// holds.
void drawCpuWriteFloats(const DrawCpuPixels& p, int32_t x, int32_t y, uint32_t count, const float* rgba);

// What a draw or a step reads (PrDrawPlanView): pixels read over what lies under them, or over a color. Transparent
// pixels outside `pixels`' box.
struct DrawCpuView {
    const DrawCpuPixels* PR_NULLABLE pixels;
    const DrawCpuView* PR_NULLABLE under;
    float color[4];                         // premultiplied, under the pixels without `under`
};

// Returns true if lowp holds what the view reads: 8-bit pixels, or half floats clipped to [0, 1] as an 8-bit surface
// clips a source that it composites, over such pixels or over a color within [0, 1].
bool drawCpuViewIsLowp(const DrawCpuView& view);

// Reads `count` pixels of row `y` from `x` of the view, at most kDrawCpuSpan, into a span's planes, in a form.
template <typename L>
void drawCpuViewColors(const DrawCpuView& view, int32_t x, int32_t y, uint32_t count, DrawCpuColors<L>& out);

// How a span composites (the draw's composite, blend mode and flags).
struct DrawCpuComposite {
    PrDrawComposite op;
    PrDrawBlendMode blend;

    // Each source composites over transparent instead of its pixel, and the product of the coverages mixes the result
    // with the pixel: a child of a knockout layer.
    bool knockout;

    // The source and the pixel composite in linear light, and the result is encoded before coverage mixes it.
    bool linear;
};

// Returns true if lowp composites as `how` says: by an operator whose result is a sum of the source and the destination
// by factors of their alphas, in the normal blend mode, encoded.
bool drawCpuCompositeIsLowp(const DrawCpuComposite& how);

// What a span composites: its colors, or one color for every pixel.
template <typename L>
struct DrawCpuSource {
    const DrawCpuColors<L>* PR_NULLABLE colors;
    typename L::Scalar color[4];
};

// Composites the source into the `count` pixels of row `y` from `x`, at most kDrawCpuSpan, mixed with them by
// `coverage`, or whole with a null coverage, which a draw computes over the same pixels as the source, from its first.
// Every result is that of the GPU executor's compositing: the paint composited onto the pixel, or onto transparent for
// a knockout draw, then mixed with the pixel by the coverage; and for the operators that add, unless knockout, the
// paint times the coverage composited. Lowp composites only what drawCpuCompositeIsLowp accepts, into 8-bit pixels.
template <typename L>
void drawCpuCompositeSpan(const DrawCpuPixels& target, int32_t x, int32_t y, uint32_t count,
    const DrawCpuSource<L>& source, const uint8_t* PR_NULLABLE coverage, const DrawCpuComposite& how);

// Composites `count` pixels of premultiplied floats, RGBA interleaved, `s` onto `d`, into `out`, as
// drawCpuCompositeSpan composites a pixel that a source covers whole: for steps that blend and composite.
void drawCpuCompositeFloats(const float* s, const float* d, uint32_t count, PrDrawComposite op, PrDrawBlendMode blend,
    float* out);

// Converts `count` premultiplied colors of floats, RGBA interleaved, from sRGB's encoding into linear light, or back,
// their straight channels each through the transfer function.
void drawCpuConvertFloats(float* rgba, uint32_t count, bool decode);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
