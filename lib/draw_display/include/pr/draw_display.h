// Displays: the display shader, which maps a frame that lib/draw rendered in half floats to a display, and presenters,
// which render plays (pr/draw_scene.h) into a surface's swap chain and present them. They live apart from lib/draw,
// whose renderers know no surface or swap chain.
//
// lib/draw renders scRGB, and leaves colors past the display to the application. The shader tone maps each color for
// the display's headroom (prColorToneMap), maps it into the display's gamut up to the headroom (prColorGamutMap), and
// encodes it as the target holds colors. Colors are premultiplied, in the frame as lib/draw renders them and in the
// target, which carries the frame's alpha to a compositor. A PQ target shows the frame over black, opaque. The gamut
// map reads a table of the most chroma at each lightness and hue (prColorGamutMaxChroma), which lies within a just
// noticeable difference of the CPU's search.
//
// A frame renders lib/draw's colors directly into the swap chain's texture if that texture holds 8-bit sRGB that the
// format does not encode. Otherwise it renders into a half-float texture that belongs to the swap chain's presenter,
// and the shader then maps that texture onto the swap chain's texture (prDrawDisplayRender). An application can also
// record the shader into a pass of its own, over a target of its own (prDrawDisplayDraw).

#pragma once

#include "pr/base.h"
#include "pr/clock.h"
#include "pr/color.h"
#include "pr/color_space.h"
#include "pr/draw_play.h"
#include "pr/draw_renderer.h"
#include "pr/gpu.h"
#include "pr/pixels.h"
#include "pr/status.h"
#include "pr/surface.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// The display shader

// The display shader on one device: its pipelines, one for each format of target that it draws into, and its gamut
// tables, each created when a frame first needs it. Every presenter of the device shares one display. A display is used
// from one thread at a time.
typedef struct PrDrawDisplay PrDrawDisplay;

// How the shader maps a frame onto its target.
typedef struct PrDrawDisplayDesc {
    // The color space of the values that the shader writes: Srgb (scRGB), SrgbLinear (linear scRGB), or Rec2100Pq
    // (HDR10's PQ in Rec. 2020's primaries). A target whose format encodes sRGB takes SrgbLinear.
    PrColorSpace target;

    float headroom;             // the display's headroom, as a multiple of SDR white; 1 or less for SDR
    PrColorSpace gamut;         // the display's primaries (PrAppDisplay::gamut)

    // SDR white in the linear values of `target`, which the shader writes SDR white as: greater than 0, from
    // prGpuSdrWhite.
    float sdrWhite;
} PrDrawDisplayDesc;

// Creates the display shader on `device`.
PrDrawDisplay* prDrawDisplayCreate(PrGpuDevice* device);

// Frees the display shader. The device's work that uses it must be done.
void prDrawDisplayDestroy(PrDrawDisplay* PR_NULLABLE display);

// Records a draw into `pass` that covers its target with `source` mapped as `desc` says. `source` holds lib/draw's
// colors in half floats, at the top left. It may be larger than the target, and it must be in the accesses of a
// fragment read. Draws nothing on a device that takes none of the display shaders.
void prDrawDisplayDraw(PrDrawDisplay* display, PrGpuPass* pass, PrGpuTexture source, const PrDrawDisplayDesc* desc);

// A frame that prDrawDisplayRender or a presenter renders a play into. `extent` is in target pixels. `clear` is the
// color that the target is cleared to, such as a scene's canvas color. `display` is the display that shows the frame
// (PrAppDisplay's color), which the frame is mapped to (PrDrawDisplayDesc), with SDR white in the swap chain's values
// from prGpuSdrWhite. `done`, if not null, is called with `doneContext` once the commands that render the frame are
// done (prGpuCommandsOnDone). `times`, if not null, takes the GPU's time on the play's prepare (PrDrawTarget).
typedef struct PrDrawDisplayPresentDesc {
    const PrDrawPlay* PR_NULLABLE play;
    PrUVec2 extent;
    PrColor16 clear;            // straight alpha
    PrColorDisplay display;
    PrGpuDoneFn PR_NULLABLE done;
    void* PR_NULLABLE doneContext;
    PrDrawGpuTimesFn PR_NULLABLE times;
    void* PR_NULLABLE timesContext;
} PrDrawDisplayPresentDesc;

// Prepares `desc->play`, if it is not null, with `frame` for a frame of a swap chain that `info` describes, recording
// into `commands`, and asks for the display shader's pipeline if the frame needs mapping. The caller acquires the swap
// chain's frame only once this returns Ok, then renders it (prDrawDisplayRender), and presents and submits it. `frame`
// belongs to the swap chain. Returns what prDrawFramePrepare returns, NotSupported if the frame needs mapping and the
// device takes none of the display shaders, and Pending while the display shader's pipeline compiles where `frame` does
// not wait for pipelines or the device cannot (prDrawFrameSetWaits). On Pending, and when it acquires no frame of the
// swap chain, the caller submits `commands`, presents nothing, and prepares again later: the swap chain shows the frame
// before.
PrStatus prDrawDisplayPrepare(PrDrawDisplay* display, PrDrawFrame* frame, PrGpuCommands* commands,
    PrGpuSwapChainInfo info, const PrDrawDisplayPresentDesc* desc);

// Renders what prDrawDisplayPrepare prepared, with the same `frame`, `commands`, `info` and `desc`, into `color`, the
// texture of the swap chain's frame, which is in the accesses of Discard: clears the target and renders the play in one
// pass, and leaves `color` in the accesses of Present. `*mapped` belongs to the swap chain: the half-float texture that
// a frame renders into if it needs mapping, zero until the first such frame. The call creates and resizes `*mapped` as
// frames need it, and releases it at a frame that does not. Returns Limit if `desc->extent` exceeds the device's
// limits, and then records nothing.
PrStatus prDrawDisplayRender(PrDrawDisplay* display, PrDrawFrame* frame, PrGpuTexture* mapped, PrGpuCommands* commands,
    PrGpuTexture color, PrGpuSwapChainInfo info, const PrDrawDisplayPresentDesc* desc);

// ---------------------------------------------------------------------------------------------------------------------
// Presenters

// Renders plays into a surface and presents them: a swap chain, a frame of the renderer, and the half-float texture
// that frames render into if the swap chain needs mapping. A presenter is used from one thread at a time.
typedef struct PrDrawDisplayPresenter PrDrawDisplayPresenter;

// The objects that a presenter renders with, the surface that it presents to, and how its swap chain presents. The
// renderer and the display must be on the same device, and they and the surface must outlive the presenter.
typedef struct PrDrawDisplayPresenterDesc {
    PrDrawRenderer* renderer;
    PrDrawDisplay* display;
    PrSurface surface;
    PrGpuSwapChainDesc swapChain;

    // The clock that the presenter times its frames' waits on (prDrawDisplayPresenterTimes), or null to time none.
    const PrClock* PR_NULLABLE clock;
} PrDrawDisplayPresenterDesc;

// Creates a presenter, and its swap chain on the renderer's device. Returns what prGpuSwapChainCreate returns. On
// failure, `*out` is null.
PrStatus prDrawDisplayPresenterCreate(const PrDrawDisplayPresenterDesc* desc,
    PrDrawDisplayPresenter* PR_NULLABLE* PR_NONNULL out);

// Waits for the frames in flight, then frees the presenter and its swap chain.
void prDrawDisplayPresenterDestroy(PrDrawDisplayPresenter* PR_NULLABLE presenter);

// Waits until the swap chain can take another frame (prGpuSwapChainWait). An application that calls this before it
// reads input and builds a frame builds the frame from the latest input.
void prDrawDisplayPresenterWait(PrDrawDisplayPresenter* presenter);

// Prepares the frame that `desc` describes (prDrawDisplayPrepare), then acquires the swap chain's next frame, renders
// into it (prDrawDisplayRender), and presents and submits it. Returns what those return, and InvalidState if the device
// cannot begin a command buffer. Nothing is presented on failure. The presenter's frame does not wait for pipelines
// (prDrawFrameSetWaits): while they compile, it returns Pending, and the swap chain shows the frame before, so the
// caller asks for another frame and reports this one as settling (PrAppOutput).
PrStatus prDrawDisplayPresenterPresent(PrDrawDisplayPresenter* presenter, const PrDrawDisplayPresentDesc* desc);

// Returns the counts of the work that preparing the last presented frame produced (prDrawFrameStats).
PrDrawStats prDrawDisplayPresenterStats(const PrDrawDisplayPresenter* presenter);

// The milliseconds that a frame of a presenter spent where its thread can block on the display. A backend blocks in one
// or the other: one waits for a frame of its swap chain, and one that presents within the window's display transaction
// submits only once the GPU has scheduled the frame.
typedef struct PrDrawDisplayPresentTimes {
    double wait;        // in prDrawDisplayPresenterWait and the swap chain's acquire, until it took the frame
    double submit;      // submitting the frame's commands
} PrDrawDisplayPresentTimes;

// Returns the times of the presenter's frame since its last prDrawDisplayPresenterWait, through its present, on the
// presenter's clock, or zeros without one.
PrDrawDisplayPresentTimes prDrawDisplayPresenterTimes(const PrDrawDisplayPresenter* presenter);

// Called on the device's thread with the pixels of the frame that a capture took: 8-bit RGBA in sRGB, with straight
// alpha and colors clamped to [0, 1]. The pixels are valid only during the call. They are empty if the frame could not
// be read.
typedef void (*PrDrawDisplayCaptureFn)(void* PR_NULLABLE context, PrPixelView rgba);

// Converts the texels of a frame that a swap chain captured (PrGpuCaptureFn), in the format and color space of `info`,
// to the pixels that `capture` takes, and calls it once with them, or with none if they are empty or cannot be
// converted. A presenter captures through it, and so does a program that presents into a swap chain of its own.
void prDrawDisplayCaptureConvert(PrPixelView texels, PrGpuSwapChainInfo info, PrDrawDisplayCaptureFn capture,
    void* PR_NULLABLE context);

// Captures the next frame that the presenter presents (prGpuSwapChainRequestCapture). That frame renders into a texture
// that the swap chain owns and is not shown. A second request before that frame replaces the first. The presenter must
// outlive the call to `capture`.
void prDrawDisplayPresenterRequestCapture(PrDrawDisplayPresenter* presenter, PrDrawDisplayCaptureFn capture,
    void* PR_NULLABLE context);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
