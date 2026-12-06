// Code shared by the CPU renderers: frames that draw directly into the texels of a pass's attachment with a native draw
// (prGpuPassNativeDraw) while the pass's work runs, on a device whose texels are in memory
// (PrGpuNativeTargetKind_Pixels).

#pragma once

#include "pr/base.h"
#include "pr/draw_renderer.h"
#include "pr/draw_renderer_backend.h"
#include "pr/raw_array.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Renders the part of `list` over `pixels` in `format`. The pixels have the render's extent.
using DrawMemoryRenderFn = void (*)(PrDrawRenderer* renderer, PrPixels pixels, PrPixelFormat format, const PrDrawList* list,
    const PrDrawPart& part);

// A frame of a renderer that draws on the CPU: the part of its list, how it renders, and the origin of each render
// since the frame was prepared. The native draws read the origins in the order that they run. A renderer that draws
// only 8 bits renders an RgbaF16 target by clamping its colors to Rgba8, drawing over them, and widening the result
// back.
struct DrawMemoryFrame : PrDrawFrame {
    PrDrawRenderer* renderer;
    PrUVec2 extent;                 // the extent of the target that the frame was prepared for
    const PrDrawList* PR_NULLABLE list;
    PrDrawPart part;
    DrawMemoryRenderFn render;
    bool halfFloat;                 // the renderer draws RgbaF16 itself
    RawArray<PrIVec2> origins;
    uint32_t drawn;
    RawArray<uint8_t> narrow;          // the 8-bit pixels of an RgbaF16 target, for a renderer that draws only 8 bits
};

// Reads the texels of `view`'s texture within `texels`, a rect in that texture's texels, and writes them to `out`,
// premultiplied, in `format` (Rgba8, Bgra8 or RgbaF16). The texture is on the memory device `device`. `out` has the
// extent of the rect rounded to whole texels. Returns false if the texture is not a texture of the device that holds
// texels in memory.
bool drawMemoryReadView(PrGpuDevice* device, const PrTextureView& view, PrRect texels, PrPixelFormat format, PrPixels out);

// Reads the texels in the rect of a Texture source, as what its texture holds now (prDrawSourceSampled), as
// drawMemoryReadView reads them. Returns false if the texture holds nothing, or not texels of the device.
bool drawMemoryReadSource(PrGpuDevice* device, const PrDrawSource& source, PrPixelFormat format, PrPixels out);

// Replaces the pixels of `target`, which are in `format`, with the texels of a Texture source, read as
// drawMemoryReadSource reads them. The top left of the source's rect goes to `origin` in the target. Texels that fall
// outside the target are dropped.
void drawMemoryWriteSource(PrGpuDevice* device, const PrDrawSource& source, PrPixels target, PrPixelFormat format,
    PrIVec2 origin);

// Creates a frame that renders with `render`. `halfFloat` is true if `render` draws RgbaF16 itself. The frame's prepare
// keeps the part of the list, which renders when the frame's passes run.
DrawMemoryFrame* drawMemoryFrameCreate(PrDrawRenderer* renderer, DrawMemoryRenderFn render, bool halfFloat);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
