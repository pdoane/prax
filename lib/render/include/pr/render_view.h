// Views: an object of the application's for each view that it draws over many frames. A view holds what outlives a
// frame for that view: its camera and jitter of the frame before, the index of its frame, and its histories, the
// device's textures and buffers that one frame writes and the next one reads.
//
// The application creates a view for each view that it keeps, such as a window's or an editor's viewport, and destroys
// it with the view. Once in a frame for each view, it calls the view's frame step (prRenderViewFrame) with the camera
// and the extent, and names the result in each frame renderer's description of that view. A renderer, or a pass of the
// application's, then imports the view's histories into the frame's graph by name (prRenderViewFrameTextures,
// prRenderViewFrameBuffer).
//
// A history holds what a frame wrote while it continues: while each frame of the view uses it at the same extent with
// the same key, and nothing begins the view again. The key is what the history's contents depend on beyond the view,
// such as the options that computed them. A history that does not continue begins again, and a pass that reads it
// starts from nothing. An application begins every history again at a camera cut (prRenderViewReset). A change of the
// scene does not begin a history by itself: a pass that cannot follow the change, as a path tracer cannot, puts the
// renderer's revision (prRenderRevision) in its key, and a pass that reprojects its history follows the scene.
//
// One thread at a time uses a view: the thread that builds frames.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/camera.h"
#include "pr/gpu.h"
#include "pr/gpu_graph.h"
#include "pr/render.h"
#include "pr/string_view.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A view that the application keeps over frames.
typedef struct PrRenderView PrRenderView;

// Creates a view of `render`, which outlives it, with no histories.
PrRenderView* prRenderViewCreate(PrRender* render);

// Frees the view and its histories. The device's work that uses them may still be running.
void prRenderViewDestroy(PrRenderView* PR_NULLABLE view);

// Begins every history of the view again at its next frame, and gives that frame no motion of the camera: a camera cut.
void prRenderViewReset(PrRenderView* view);

// One frame of a view.
typedef struct PrRenderViewFrameDesc {
    PrCamera camera;            // without jitter
    PrUVec2 extent;             // of the view's targets, in pixels

    // The offset of the frame's samples from the centers of the pixels, in pixels, x to the right and y down. A
    // renderer moves its camera's projection by it (prRenderViewFrameCamera). Zero samples the centers.
    PrVec2 jitter;
} PrRenderViewFrameDesc;

// Returns a frame at the centers of the pixels. The caller sets the camera and the extent.
PrRenderViewFrameDesc prRenderViewFrameDescDefault(void);

// A view's state for one frame of one graph, in the graph's memory.
typedef struct PrRenderViewFrame {
    PrRenderView* view;
    PrCamera camera;            // without jitter
    PrUVec2 extent;
    PrVec2 jitter;

    // The camera and the jitter of the view's frame before this one. A frame that does not continue the view has its
    // own camera and jitter here, and so no motion of the camera.
    PrCamera previousCamera;
    PrVec2 previousJitter;

    // The frames of the view before this one, from zero, which a sequence of samples takes as its index. It counts on
    // through a reset.
    uint32_t index;

    // The view's last frame was the one before this, at the same extent, and nothing has begun the view again since.
    bool continues;
} PrRenderViewFrame;

// Adds a frame of the view, and returns its state in the graph's memory. The application calls it once in a frame for
// each view, after the frame began (prRenderFrameBegin), and names the result in each renderer's description of the
// view.
const PrRenderViewFrame* prRenderViewFrame(PrRenderView* view, PrGpuGraph* graph, const PrRenderViewFrameDesc* desc);

// Returns the frame's camera with its jitter: the projection moved by the jitter's pixels, for the renderer that draws
// the frame.
PrCamera prRenderViewFrameCamera(const PrRenderViewFrame* frame);

// Adds a pass that writes the motion of each pixel of a view whose surfaces did not move (pr/render_reproject.slang),
// from the frame's reversed depth `depth`, and returns it: a texture at the view's extent of Rg16F. The motion is the
// camera's alone, so a pixel of a surface that moved has the motion of the point that its depth gives. A renderer that
// knows each pixel's surface writes its own motion instead. Returns none on a device without bindless.
PrGpuGraphTexture prRenderViewFrameMotion(PrRender* render, PrGpuGraph* graph, const PrRenderViewFrame* frame,
    PrGpuGraphTexture depth);

// A history of two textures at the view's extent, in a frame's graph: what the frame before wrote, and what this frame
// writes. The two exchange their parts at each frame.
typedef struct PrRenderViewTextures {
    PrGpuGraphTexture previous; // none if the history begins this frame
    PrGpuGraphTexture next;     // written whole by this frame, and read by the next

    // The frames that `previous` holds: 0 if the history begins this frame, and 1 more for each frame since.
    uint32_t frames;
} PrRenderViewTextures;

// Imports the history `name` of the frame's view, of two textures of `format` at the view's extent, into `graph`, and
// returns it. `key` is what the history depends on beyond the view, which the call copies. The history continues if the
// view's frame before used it with the same format and key, and the frame continues the view. `previous` is in the
// accesses of PrGpuAccessFlag_ShaderRead, and `next` is a result of the frame, so the passes that write it are
// recorded. A frame uses a history at most once. Both textures are sampled and storage textures. Returns no textures if
// the device cannot make them.
PrRenderViewTextures prRenderViewFrameTextures(const PrRenderViewFrame* frame, PrGpuGraph* graph, PrStringView name,
    PrGpuFormat format, PrByteView key);

// A history of one buffer, which each frame reads and writes in place.
typedef struct PrRenderViewBuffer {
    PrGpuGraphBuffer buffer;

    // The frames that the buffer holds before this one: 0 if the history begins this frame, and its contents are
    // undefined.
    uint32_t frames;

    // A number that the history keeps for the pass that writes it, such as the samples that the buffer sums. It is 0
    // when the history begins, and the pass changes it in the frame. It is valid until the view's next frame.
    uint32_t* count;
} PrRenderViewBuffer;

// Imports the history `name` of the frame's view, of a storage buffer of `size` bytes, into `graph`, and returns it, as
// prRenderViewFrameTextures does for textures. The buffer is a result of the frame. Returns no buffer if the device
// cannot make it.
PrRenderViewBuffer prRenderViewFrameBuffer(const PrRenderViewFrame* frame, PrGpuGraph* graph, PrStringView name,
    uint64_t size, PrByteView key);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
