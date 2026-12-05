// The Blend2D draw backend: renders with Blend2D on a memory device (PrGpuNativeTargetKind_Pixels), drawing directly
// into each frame's passes with native draws.

#pragma once

#include "pr/base.h"
#include "pr/draw_glyph.h"
#include "pr/draw_renderer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// How the backend draws.
typedef struct PrDrawBlend2dOptions {
    // Zero renders synchronously on the calling thread. Any other count renders asynchronously on that many workers,
    // including the calling thread.
    uint32_t threads;

    PrDrawGlyphDecoder* PR_NULLABLE glyphDecoder;   // draws SVG and bitmap glyphs; without it, they draw nothing

} PrDrawBlend2dOptions;

// Returns the default options: synchronous rendering and no glyph decoder.
PrDrawBlend2dOptions prDrawBlend2dOptionsDefault(void);

// Creates a renderer on `device`, which must keep its texels in memory (PrGpuNativeTargetKind_Pixels). The renderer
// draws into Rgba8 and Bgra8 attachments. Null options mean the defaults. Returns null if the device does not keep its
// texels in memory. The device must outlive the renderer.
PrDrawRenderer* PR_NULLABLE prDrawBlend2dCreate(PrGpuDevice* device, const PrDrawBlend2dOptions* PR_NULLABLE options);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
