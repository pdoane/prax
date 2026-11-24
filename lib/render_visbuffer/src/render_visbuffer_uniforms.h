// The visibility buffer renderer's uniforms, which C++ fills and the renderer's shaders read. C++ and Slang compile
// this file and read the structure as it is written here (pr/render_records.h). A draw's push data is its content's
// (PrRenderDrawPush).

#pragma once

#include "pr/render_probe_records.h"
#include "pr/render_records.h"

#if defined(__cplusplus)
PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {
#endif

// The most contents of a frame that the renderer draws: a pixel's visibility names its content in 8 bits, and the
// uniforms hold each content's words.
PR_RENDER_CONSTANT(kRenderVisbufferMaxContents, 16)

// Four words, aligned to 16 bytes, as the shaders align a 4-vector: an array of them lies alike in C++ and in a
// constant buffer.
#if defined(__SLANG__)
typedef uint4 RenderVisbufferWords;
#else
struct RenderVisbufferWords {
    PR_RENDER_VEC4_ALIGN uint32_t x;
    uint32_t y;
    uint32_t z;
    uint32_t w;
};
#endif

// The uniforms of every draw of one pass of a view. A device with bindless reads the resources by the handles here.
struct RenderVisbufferUniforms {
    PrRenderCameraRecord camera;            // the camera of the view, or an exposure of 1 for the shadow's
    PrRenderShadowRecord shadow;            // the light's view, which the shadow's map is drawn in
    PrRenderEnvironmentRecord environment;
    PrRenderBehindRecord behind;
    PrRenderProbeRecord probes;             // the frame's probe volume, or a record of none

    uint32_t materials;                     // the buffer of the renderer's materials' records
    uint32_t tables;                        // the texture that holds the tables of the shader set
    uint32_t _pad0;
    float time;                             // the frame's time, in seconds

    uint32_t view;                          // the view that the pass draws: kPrRenderViewCamera or kPrRenderViewLight
    uint32_t visibility;                    // the content, the draw and the triangle that each pixel of the view shows
    uint32_t content;                       // the content that the visibility pass draws
    uint32_t depth;                         // the view's depth, which the motion pass reads

    // The view's traced shadows: the ratio of each pixel's light of an area that reaches it (pr/render_ray_shadows.h),
    // or none, and the storage handle of the motion that the motion pass writes.
    uint32_t areaShadows;
    uint32_t motion;

    // What the view shows in place of its color (PrRenderVisbufferShow), and the texture that it reads for it.
    uint32_t show;
    uint32_t shown;

    // The rows of the matrices that map the world to the view's clip space without jitter, in this frame and the frame
    // before, which the motion pass reads, and of the matrix from clip space to the world with jitter.
    PrRenderVec4 current[4];
    PrRenderVec4 previous[4];
    PrRenderVec4 clipToWorld[4];

    // By content, the kind of its geometry, four to an element, and the words that its triangles read
    // (PrRenderContentViewInfo).
    RenderVisbufferWords contentKinds[kRenderVisbufferMaxContents / 4];
    RenderVisbufferWords contentWords[kRenderVisbufferMaxContents];

    PrRenderClusterRecord clusters;         // the view's lights: the light set, and its clusters
};

#if defined(__cplusplus)
} // namespace pr_impl

PR_ASSUME_NONNULL_END
#endif
