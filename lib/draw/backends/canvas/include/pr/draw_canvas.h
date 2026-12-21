// The Canvas 2D backend of lib/draw: an executor that translates plays (pr/draw_translate.h) into calls on the 2D
// context of a web page's canvas, on a device whose textures are canvases (PrGpuCanvas). A frame draws into the canvas
// of its pass's attachment while the pass's work runs (prGpuPassNativeDraw), and the browser rasterizes the paths,
// strokes, gradients, patterns, images and shadows.
//
// The context matches lib/draw's specified output as closely as it can, but it always antialiases, draws in 8-bit sRGB
// with the browser's own rasterization, and draws glyphs from their unhinted outlines. A layer with an effect draws
// into a canvas of its own. What the context cannot draw, such as a layer's filter other than a chain of blurs and drop
// shadows, a projected layer or a brush that the context has no paint for, the rasterizer that the host gives it
// renders on the same device, and the context draws its pixels.

#pragma once

#include "pr/base.h"
#include "pr/draw_renderer_backend.h"
#include "pr/gpu.h"
#include "pr/status.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates the Canvas 2D executor on `device`, which a host passes to prDrawRendererCreate, which owns it from then on.
// The executor rasterizes with `rasterizer`, a renderer on the same device that draws into memory, such as the CPU
// renderer, which reads the device's textures in place; it takes ownership of the rasterizer, also on failure. Without
// a rasterizer, what would rasterize draws nothing. Returns NotSupported if the device's textures are not canvases kept
// in sync with texels in memory, and Lost if the device is lost.
PrStatus prDrawCanvasCreate(PrGpuDevice* device, PrDrawRenderer* PR_NULLABLE rasterizer,
    PrDrawExecutor* PR_NULLABLE* PR_NONNULL out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
