// The CPU draw backend: renders on a memory device (PrGpuNativeTargetKind_Pixels) by drawing directly into the texels
// of each frame's passes with native draws (prGpuPassNativeDraw).

#pragma once

#include "pr/base.h"
#include "pr/draw_glyph.h"
#include "pr/draw_renderer.h"
#include "pr/gpu.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// How the backend draws.
typedef struct PrDrawCpuOptions {
    PrDrawGlyphDecoder* PR_NULLABLE glyphDecoder;   // draws SVG and bitmap glyphs; without it, they draw nothing

    // Draws each glyph at the phase of a target pixel that an atlas holds it at (prDrawGlyphPlace), as a backend that
    // draws glyphs from an atlas does, instead of exactly where its run places it. A glyph then covers the same pixels
    // wherever its run puts it within the phase, so runs that a document splits differently draw alike.
    bool glyphPhases;
} PrDrawCpuOptions;

// Returns the default options: no glyph decoder, and glyphs drawn at the positions that their runs give.
PrDrawCpuOptions prDrawCpuOptionsDefault(void);

// Creates a renderer on `device`, which must keep its texels in memory (PrGpuNativeTargetKind_Pixels), as a memory
// device does. The renderer draws into Rgba8, Bgra8 and Rgba16F attachments, and blends sRGB-encoded values. A group
// layer (PrDrawGroupLayer) is a texture on the device, in Rgba8 or Rgba16F. The device must outlive the renderer. Null
// options mean the defaults. Returns null if the device does not keep its texels in memory.
PrDrawRenderer* PR_NULLABLE prDrawCpuCreate(PrGpuDevice* device, const PrDrawCpuOptions* PR_NULLABLE options);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
