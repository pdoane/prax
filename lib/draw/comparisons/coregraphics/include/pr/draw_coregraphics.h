// The CoreGraphics draw backend: renders with Quartz 2D on a memory device (PrGpuNativeTargetKind_Pixels), drawing
// directly into each frame's passes with native draws.

#pragma once

#include "pr/base.h"
#include "pr/draw_glyph.h"
#include "pr/draw_renderer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// How the backend draws.
typedef struct PrDrawCoreGraphicsOptions {
    bool fontSmoothing;                           // Quartz's font smoothing, which thickens glyphs
    PrDrawGlyphDecoder* PR_NULLABLE glyphDecoder; // draws SVG and bitmap glyphs; without it, they draw nothing

} PrDrawCoreGraphicsOptions;

// Returns the default options: font smoothing on, and no glyph decoder.
PrDrawCoreGraphicsOptions prDrawCoreGraphicsOptionsDefault(void);

// Creates a renderer on `device`, which must keep its texels in memory (PrGpuNativeTargetKind_Pixels). The renderer
// draws into Rgba8 and Bgra8 attachments through an sRGB bitmap context. Null options mean the defaults. Returns null
// if the device does not keep its texels in memory. The device must outlive the renderer.
PrDrawRenderer* PR_NULLABLE prDrawCoreGraphicsCreate(PrGpuDevice* device, const PrDrawCoreGraphicsOptions* PR_NULLABLE options);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
