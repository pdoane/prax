// The Canvas 2D GPU backend: a memory device (pr/gpu_memory.h) whose Rgba8 and Bgra8 textures are also web page
// canvases. A native draw renders into a texture either through its canvas's 2D context (PrGpuNativeTargetKind_Canvas),
// as lib/draw's Canvas 2D renderer does, or into its texels (PrGpuNativeTargetKind_Pixels), as lib/draw's CPU renderer
// does. The device keeps the canvas and the texels in sync.
//
// A swap chain presents to a surface of kind PrSurfaceKind_HtmlElement. Its textures are the element's canvas, so what
// is drawn through the canvas appears without a copy. They hold Rgba8 in sRGB for every color intent, and the canvas
// displays them as opaque.
//
// The device keeps its textures' canvases in lib/gpu's table `prGpuCanvases` (gpu_canvas.js, PrGpuCanvas). A canvas
// holds premultiplied colors in sRGB encoding, like a texture's texels, so a native draw produces the same result in
// either.

#pragma once

#include "pr/base.h"
#include "pr/gpu.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates a device, as prGpuDeviceCreate does. Its creation fails with NotSupported outside a web page. Null `options`
// means the defaults, of which only the pool and the ready callback apply.
PrGpuDevice* prGpuCanvas2dCreate(const PrGpuDeviceOptions* PR_NULLABLE options);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
