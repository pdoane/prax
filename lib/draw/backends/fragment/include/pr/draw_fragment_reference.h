// The fragment renderer's reference paths. Each renders what one of the renderer's optimizations renders, without the
// optimization, so that a test checks the optimization against it and a benchmark measures what the optimization saves.
// A host has no use for them: the renderer's own paths render the same pixels at less cost.

#pragma once

#include "pr/base.h"
#include "pr/draw_renderer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The reference paths that a renderer takes, each in place of an optimization.
enum {
    // Draws every instance with the general pipeline, in the order that the list draws them, in place of each run of
    // instances with the smallest pipeline that renders them all.
    PrDrawFragmentReferenceFlag_GeneralPipeline = 1u << 0,

    // Shades every pixel of each instance's quad, in place of only the pixels that can show: it shades pixels that an
    // instance covers nothing of, such as the middle of a ring, and pixels that a later opaque rectangle hides.
    PrDrawFragmentReferenceFlag_WholeQuads = 1u << 1,

    // Draws every layer in a texture and a pass of its own, in place of drawing each small layer whose pass can move as
    // a box of a texture that it shares with other such layers, in one pass with theirs.
    PrDrawFragmentReferenceFlag_OwnLayers = 1u << 2,

    // Walks an embedded list's commands at every embed, in place of copying the records that an earlier frame made for
    // the list where a frame embeds it in the same state, or in the same state moved by whole target pixels. A frozen
    // list's records depend only on its commands and on the state where it is embedded: the transform, the clip, the
    // opacity, how it composites and the surface that it draws into.
    PrDrawFragmentReferenceFlag_WalkEmbeds = 1u << 3,

    // Renders in every frame the layers that the renderer keeps from frame to frame: the areas of settled lists
    // (prDrawListIsSettled) that a paint, a mask or a filter samples.
    PrDrawFragmentReferenceFlag_RedrawLayers = 1u << 4,

    // Resolves every texture of Y'CbCr that a frame reads into an RGB texture of its own, which its image paints
    // sample, in place of sampling and converting the planes in the paint where the device has bindless.
    PrDrawFragmentReferenceFlag_ResolvePictures = 1u << 5,
};
typedef uint8_t PrDrawFragmentReferenceFlags;

// Makes the renderer take the reference paths that `flags` names. The renderer is one that prDrawFragmentCreate made,
// and it has prepared no frame.
void prDrawFragmentSetReference(PrDrawRenderer* renderer, PrDrawFragmentReferenceFlags flags);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
