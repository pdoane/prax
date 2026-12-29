// Renderers: draw plays (pr/draw_play.h) into textures on a GPU device (pr/gpu.h).
//
// A renderer is lib/draw's planner and an executor. Preparing a frame plans the play (pr/draw_plan.h), then the
// executor records the plan's offscreen passes; rendering the frame draws the plan's last passes into the caller's
// pass. Every renderer plans alike, so the GPU and CPU renderers differ only in how they compute pixels. A backend's
// own constructor creates its executor (pr/draw_renderer_backend.h), the GPU backend's on a device with shaders and the
// CPU backend's on a memory device (PrGpuNativeTargetKind_Pixels), and the host passes the executor to
// prDrawRendererCreate.
//
// The host owns the device, the command buffers and the passes. For each frame that it presents, it prepares a frame
// object once, outside any pass, then opens its pass in the same command buffer and renders the frame object once, and
// then submits the command buffer before it prepares the frame object again. A host that renders nothing after a
// prepare, as when a swap chain has no frame for it, still submits: the prepare's passes draw what later prepares read.
// Cancelling the command buffer instead (prGpuCommandsCancel) is safe, and costs the next prepare drawing again what
// the cancelled one drew. The command buffers of different frame objects may be submitted in any order: no frame object
// reads what another drew.
//
// A prepare that returns Pending records nothing into the command buffer and renders nothing: the device still compiles
// what the plan draws with. The compilations that the prepare asked for run together, and the host shows what it showed
// before, submits what else it recorded, and prepares the frame again later, such as at the display's next refresh,
// from its event loop.
//
// A renderer and its frames are used by one thread at a time.

#pragma once

#include "pr/base.h"
#include "pr/color.h"
#include "pr/draw.h"
#include "pr/draw_glyph.h"
#include "pr/draw_plan.h"
#include "pr/draw_play.h"
#include "pr/geom.h"
#include "pr/gpu.h"
#include "pr/pixels.h"
#include "pr/status.h"
#include "pr/string_view.h"
#include "pr/texture_cache.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A renderer of plays on one device.
typedef struct PrDrawRenderer PrDrawRenderer;

// A play prepared for rendering, and what the renderer keeps for the frames that it presents: the plan, the surfaces
// that it keeps from one prepare to the next, and the executor's work.
typedef struct PrDrawFrame PrDrawFrame;

// ---------------------------------------------------------------------------------------------------------------------
// Targets

// Redraws what lies beneath a render, over `area` of the render's pixels, into `pass`, a pass that the renderer owns,
// just begun over a transparent texture of the render's format with the top left of `area` at its origin. Called while
// preparing, once for each region that backdrops read.
typedef void (*PrDrawBeneathFn)(void* PR_NULLABLE context, PrGpuPass* pass, PrIRect area);

// Where a render finds what lies beneath it.
enum {
    PrDrawBeneathKind_Color,       // a solid color
    PrDrawBeneathKind_Texture,     // a texture that the renderer samples
    PrDrawBeneathKind_Draw,        // a function that draws it again
};
typedef uint8_t PrDrawBeneathKind;

// What lies beneath a render, for a backdrop to read. A zero value is transparent.
typedef struct PrDrawBeneath {
    PrDrawBeneathKind kind;
    PrColor16 color;                        // Color: straight alpha
    PrGpuTexture texture;                   // Texture: the render's pixel (0, 0) at `origin`, `extent` texels
    PrUVec2 extent;
    PrIVec2 origin;
    PrDrawBeneathFn PR_NULLABLE draw;      // Draw
    void* PR_NULLABLE context;
} PrDrawBeneath;

// The GPU's time on the work that preparing a frame recorded, in milliseconds, by what the work was for: the spans'
// shares (PrGpuSpanTime), which split the time during which several spans' work ran between them, so the times add up
// to at most the command buffer's. The render into the caller's pass is the caller's to time.
typedef struct PrDrawGpuTimes {
    double data;                                // placing the frame's data
    double surfaces[PrDrawSurfaceCause_Count];  // the passes into each cause's surfaces, with the steps that feed them;
                                                // passes that share a render pass share its time evenly
    uint32_t untimed;                           // spans of the work that the device did not time (kPrGpuMaxSpans)
} PrDrawGpuTimes;

// Called once the commands that a prepare recorded into are done, on the thread that a PrGpuSpansFn is called on, with
// the times of the prepare's work, or with null if the commands were cancelled or the device was lost.
typedef void (*PrDrawGpuTimesFn)(void* PR_NULLABLE context, const PrDrawGpuTimes* PR_NULLABLE times);

// What a frame renders into. A render blends encoded extended sRGB; an 8-bit target clamps to [0, 1], and an RgbaF16
// target keeps colors outside it. The renderer maps no colors for a display.
typedef struct PrDrawTarget {
    PrUVec2 extent;
    PrPixelFormat format;                       // Rgba8, Bgra8 or RgbaF16

    // The caller's command buffer, which preparing records into, and the render's pass after it.
    PrGpuCommands* commands;

    const PrDrawBeneath* PR_NULLABLE beneath;  // null for transparent

    // Times the prepare's work on the GPU, where the device has PrGpuFeatureFlag_SpanTimestamps: the prepare spans its
    // work (prGpuCommandsBeginSpan), and `times` takes their times. Null to time nothing. A prepare that records
    // nothing calls nothing.
    PrDrawGpuTimesFn PR_NULLABLE times;
    void* PR_NULLABLE timesContext;
} PrDrawTarget;

// ---------------------------------------------------------------------------------------------------------------------
// Statistics

// The most pipelines that an executor reports in PrDrawStats.
enum { kPrDrawStatsMaxPipelines = 64 };

// What one of the executor's pipelines drew.
typedef struct PrDrawPipelineStats {
    PrStringView name;
    uint32_t primitives;
    uint32_t draws;
    uint64_t pixels;            // of the primitives' boxes within their clips' rectangles
} PrDrawPipelineStats;

// How the executor read the images that a frame's draws sample, each once: in place, where their textures hold them, or
// through a copy, counted by the first of these that makes one: part of a texture whose paints would read past it, a
// limit of brightness that its texels may pass, straight alpha that a filter reads, or a picture of Y'CbCr resolved
// into RGB.
typedef struct PrDrawImageStats {
    uint32_t inPlace;
    uint32_t extracted;
    uint32_t limited;
    uint32_t premultiplied;
    uint32_t resolved;
} PrDrawImageStats;

// Counts of what preparing a frame did: the counts of its plan, which a steady prepare reports as the plan that it
// keeps does; what this prepare did to make the plan; and the executor's counts, which it fills.
typedef struct PrDrawStats {
    PrDrawPlanCounts plan;

    // This prepare.
    uint32_t fragmentsTaken;        // the lists' fragments of the stream that it took, and those that it planned and
    uint32_t fragmentsPlanned;      // kept
    uint32_t atlasRasterized;       // atlas entries that it rasterized
    uint32_t colorGlyphsDrawn;      // glyphs that it drew into the pages of the frame's color atlas
    uint64_t keptTexels;            // the texels of the frame's Kept surfaces, over their mip levels

    // The executor.
    uint32_t devicePasses;          // render passes on the device, the target's included
    uint32_t deviceDraws;
    uint32_t primitives;
    uint64_t uploadBytes;
    uint64_t surfaceBytes;          // bytes of the textures that the executor keeps for surfaces, over every frame
    PrDrawImageStats images;
    uint32_t devicePipelines;       // the device's pipelines that the frame draws with, each of which a cold device
                                    // compiles before the frame draws
    uint32_t compilingPipelines;    // pipelines that the frame drew by others while they compile, which a later frame
                                    // draws with once they are ready
    uint32_t pipelineCount;
    PrDrawPipelineStats pipelines[kPrDrawStatsMaxPipelines];
} PrDrawStats;

// ---------------------------------------------------------------------------------------------------------------------
// Renderers

// Options that every renderer takes.
typedef struct PrDrawRendererOptions {
    // Records the glyphs that a font holds as bitmap strikes' images or SVG documents (prDrawGlyphDecoderSetDecode),
    // and outlives the renderer; without it, or for a glyph that no decoder of it draws, such glyphs draw their
    // outlines.
    const PrDrawGlyphDecoderSet* PR_NULLABLE glyphDecoders;

    // The texels, over every mip level, that the Kept surfaces of each frame object may hold.
    uint64_t surfaceBudget;
} PrDrawRendererOptions;

// Returns options without glyph decoders, and a budget of 8M texels.
PrDrawRendererOptions prDrawRendererOptionsDefault(void);

// Frees the renderer. Its frames must be destroyed first.
void prDrawRendererDestroy(PrDrawRenderer* PR_NULLABLE renderer);

// Returns the name of the renderer's executor, such as "gpu" or "cpu", and its device.
PrStringView prDrawRendererName(const PrDrawRenderer* renderer);
PrGpuDevice* prDrawRendererDevice(const PrDrawRenderer* renderer);

// Returns true if the renderer renders in memory: its device draws into pixels (PrGpuNativeTargetKind_Pixels), wraps
// the caller's pixels in textures, and holds the texels of its textures in memory (PrGpuNativeTextureKind_Pixels), as a
// memory device does. Such a renderer renders over the caller's pixels (prDrawRendererRenderPixels), and the texels of
// the textures that its plays draw are read in place, at once, on any platform.
bool prDrawRendererRendersInMemory(const PrDrawRenderer* renderer);

// Makes the renderer's planner take the reference paths that `flags` names, in place of its optimizations. The renderer
// has prepared no frame. A host has no use for them.
void prDrawRendererSetReference(PrDrawRenderer* renderer, PrDrawPlanReferenceFlags flags);

// The maximum side length of a render, in pixels.
enum { kPrDrawRenderMaxSize = 16384 };

// Creates a frame with nothing prepared, which waits for pipelines (prDrawFrameSetWaits), or frees one.
PrDrawFrame* prDrawFrameCreate(PrDrawRenderer* renderer);
void prDrawFrameDestroy(PrDrawFrame* PR_NULLABLE frame);

// Sets and returns whether preparing the frame blocks until the pipelines that its plan draws with have compiled, where
// the device can wait for them (PrGpuFeatureFlag_PipelineWait). A frame that does not wait, or one on a device that
// cannot, returns Pending instead, so that the host's thread goes on with its events while they compile, as a
// presenter's does.
void prDrawFrameSetWaits(PrDrawFrame* frame, bool waits);
bool prDrawFrameWaits(const PrDrawFrame* frame);

// Plans the play for `target`, replacing what the frame held, and records the plan's offscreen passes into the target's
// commands, outside any pass. What the play names stays alive and unchanged until the frame is prepared again or
// destroyed. Returns Limit for a render larger than kPrDrawRenderMaxSize on a side, NotSupported for a format other
// than Rgba8, Bgra8 and RgbaF16, and Pending while the device compiles a pipeline that the plan draws with and that
// nothing ready stands in for, where the frame does not wait for it (prDrawFrameSetWaits). On failure, and on Pending,
// the frame has nothing prepared. On Pending, the prepare recorded nothing into the target's commands.
PrStatus prDrawFramePrepare(PrDrawFrame* frame, const PrDrawPlay* play, const PrDrawTarget* target);

// Draws the prepared frame into the caller's pass, in the command buffer that preparing recorded into, over the
// rectangle of the frame's size at `origin` of the pass's attachments. Leaves the viewport and scissor over the whole
// attachments.
void prDrawFrameRender(PrDrawFrame* frame, PrGpuPass* pass, PrIVec2 origin);

// Returns the counts of what preparing the frame did.
PrDrawStats prDrawFrameStats(const PrDrawFrame* frame);

// Returns the frame's plan, for tests and diagnostics, or null if nothing is prepared.
const PrDrawPlan* PR_NULLABLE prDrawFramePlan(const PrDrawFrame* frame);

// Renders the play over the caller's `pixels`, premultiplied encoded extended sRGB in Rgba8, Bgra8 or RgbaF16, which
// lie beneath the render for its backdrops and hold the result when the call returns. Returns NotSupported unless the
// renderer's device draws into memory (PrGpuNativeTargetKind_Pixels), and otherwise what preparing returns.
PrStatus prDrawRendererRenderPixels(PrDrawRenderer* renderer, const PrDrawPlay* play, PrPixels pixels, PrPixelFormat format);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
