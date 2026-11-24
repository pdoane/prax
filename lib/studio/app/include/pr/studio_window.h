// Studio's windows: an application's kit in a window of the platform, rendered with lib/draw on the Studio
// application's GPU device (pr/studio_app.h).
//
// A window makes what a kit draws with, over its Studio application's fonts and shaper: a layout tree, lib/ui's context
// over the tree, and a kit in Studio's theme. The theme follows the system's color scheme unless the application
// chooses one.
//
// Each frame runs the rounds that the application declares, plays the tree's scene into a draw list, and renders the
// list into the window's swap chain. The render pass clears to the scene's canvas color (prLayoutSceneCanvasColor), and
// the list does not fill the canvas. The canvas color is the root's background. If a view covers the window beneath the
// rest of the application, the canvas color is the view's background instead. Such a view declares its background on
// its box, and does not paint it, because the clear already fills it.
//
// If the swap chain holds more than 8-bit sRGB, the list renders into a texture of half floats, which the display
// shader maps to the display (pr/draw_display.h).
//
// In a Desktop application, the window hosts the portals of its context (prUiSetHost): each menu, tooltip or dialog
// that floats over the window shows in a Popup or Dialog window that the window owns. The window's frame lays them out
// with the rest of its tree, and each of their windows draws its portal from that frame. Their windows take the
// window's cursor and drop answer, and the window's output names the one that holds the caret of the text being edited.
// Each Studio window hosts only its own portals.
//
// The user's request to close a window closes it unless the window's event callback takes the request.
//
// A window is used from the thread that runs its application.

#pragma once

#include "pr/app.h"
#include "pr/base.h"
#include "pr/color.h"
#include "pr/draw_list.h"
#include "pr/font_set.h"
#include "pr/gpu.h"
#include "pr/gpu_graph.h"
#include "pr/kit.h"
#include "pr/kit_theme.h"
#include "pr/kit_title_bar.h"
#include "pr/layout_tree.h"
#include "pr/pixels.h"
#include "pr/status.h"
#include "pr/string_view.h"
#include "pr/text.h"
#include "pr/ui.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A window while it runs, and what its kit draws with.
typedef struct PrStudioWindow PrStudioWindow;

// The Studio application that a window belongs to (pr/studio_app.h).
typedef struct PrStudioApp PrStudioApp;

// Called once the window, its kit and its device are made, before the first frame. Returns false to close the window.
typedef bool (*PrStudioWindowOpenFn)(void* PR_NULLABLE context, PrStudioWindow* window);

// Called at the start of each frame, before its rounds, as the application's model takes what arrived since the last.
typedef void (*PrStudioWindowFrameFn)(void* PR_NULLABLE context, PrStudioWindow* window, const PrAppFrame* frame);

// Called at the start of each frame with Studio's palette for the user's preferred color scheme in `palette`, which the
// application changes or replaces to give the kit its colors. The kit takes the palette when it changes. Its fonts and
// the looks of its widgets derive from the theme, and the window keeps them.
typedef void (*PrStudioWindowPaletteFn)(void* PR_NULLABLE context, PrStudioWindow* window,
    const PrAppUserPreferences* preferences, PrKitPalette* palette);

// Called with each event of the window before the window's context takes it. Returns true if the application took the
// event, which the context then never sees. The window asks for a frame either way. The events of the windows that show
// the context's portals go to the context alone.
typedef bool (*PrStudioWindowEventFn)(void* PR_NULLABLE context, PrStudioWindow* window, const PrAppEvent* event);

// Declares a round of the application under `root`, which is a panel on the app background that fills the viewport,
// within its safe area (PrAppFrame::safeArea) and below the application's title bar, if it has one. The viewport is
// `extent` px.
typedef void (*PrStudioWindowBuildFn)(void* PR_NULLABLE context, PrStudioWindow* window, PrLayoutNode root, PrVec2 extent);

// Declares the content of the application's own title bar in each round, in `row`, which lies between the system's
// buttons and the window's own (prKitTitleBar). The controls in it take presses, and the rest of the bar drags the
// window. A fullscreen window has no title bar, and `row` then sits at the top of the content.
typedef void (*PrStudioWindowTitleBarFn)(void* PR_NULLABLE context, PrStudioWindow* window, PrLayoutNode row);

// Called once a frame's rounds are laid out. Returns true if another frame would show something different.
typedef bool (*PrStudioWindowLaidOutFn)(void* PR_NULLABLE context, PrStudioWindow* window);

// Called once a frame is drawn, with the draw list that it played the tree's scene into, which is valid during the
// call, the extent of the frame in target pixels, and the canvas's color, which the list leaves unfilled.
typedef void (*PrStudioWindowDrawnFn)(void* PR_NULLABLE context, PrStudioWindow* window, const PrDrawList* list,
    PrUVec2 extent, PrColor canvas);

// Called when the window stops drawing, with why, and again with Ok once it draws again. The window draws with the
// application's GPU device and a swap chain of its own. When either cannot be made, as while the device is lost, the
// window keeps trying at each frame and stays open. The device's first creation is not a stop.
typedef void (*PrStudioWindowDrawStatusFn)(void* PR_NULLABLE context, PrStudioWindow* window, PrStatus status);

// Called as the window closes, after its last frame and before its kit is freed, whether or not it opened. `status` is
// Ok unless the window could not open: InvalidState if the application's open refused.
typedef void (*PrStudioWindowCloseFn)(void* PR_NULLABLE context, PrStudioWindow* window, PrStatus status);

// How long a frame took, by its phases, in milliseconds: waiting for the swap chain, running the rounds, taking the
// tree's scene, playing it into the draw list, and rendering the list. The gap is the time since the last frame ended,
// and the input wait the time since the oldest event that no frame had taken arrived, or zero.
typedef struct PrStudioWindowFrameTimes {
    PrVec2 extent;                  // of the viewport, in px
    uint32_t rounds;
    double total;
    double wait;
    double build;
    double scene;
    double play;
    double render;
    double gap;
    double inputWait;
} PrStudioWindowFrameTimes;

// Called with the times of each frame.
typedef void (*PrStudioWindowTraceFn)(void* PR_NULLABLE context, const PrStudioWindowFrameTimes* times);

// What a window shows, and the application's callbacks.
typedef struct PrStudioWindowDesc {
    PrStringView title;
    PrUVec2 extent;                 // of the window at first, in px

    // The least and the greatest extent that the user can resize the window to (prAppWindowSetExtentLimits).
    PrUVec2 minExtent;
    PrUVec2 maxExtent;

    // What the window is to the system, and how it opens (PrAppWindowDesc). A Dialog or a Popup belongs to `parent`.
    // With a backdrop other than Opaque, the window's panel has no background, and the backdrop shows wherever the
    // application's own panels do not cover it. A transparent window can show a backdrop for its life
    // (PrAppWindowDesc::transparent), and its swap chain presents alpha (PrGpuSwapChainFlag_Transparent). A window that
    // opens with a backdrop is transparent. A Custom decoration shows the title bar that `titleBar` fills.
    PrAppWindowRole role;
    PrStudioWindow* PR_NULLABLE parent;
    bool modal;
    PrAppWindowDecoration decoration;
    PrAppWindowBackdrop backdrop;
    bool transparent;
    bool hidden;
    bool pointerPassthrough;
    PrAppWindowPlacement placement;
    PrAppDisplayPosition position;
    PrAppPopupPlacement popup;

    // What the window's swap chain shows. Sdr, the zero value, suits a window whose colors are all in sRGB. Hdr shows
    // colors outside sRGB's gamut and brighter than SDR white, as a color picker or a wide-gamut image needs. WideGamut
    // shows colors outside sRGB's gamut, and maps brighter ones down to SDR white. On a display that can show them, Hdr
    // and WideGamut cost textures of half floats: each image of the swap chain, and a texture of the window's size that
    // the list renders into.
    PrGpuSwapChainIntent intent;

    PrStudioWindowOpenFn PR_NULLABLE open;
    PrStudioWindowPaletteFn PR_NULLABLE palette;    // or null for Studio's palette of the preferred color scheme
    PrStudioWindowFrameFn PR_NULLABLE beginFrame;
    PrStudioWindowEventFn PR_NULLABLE event;
    PrStudioWindowBuildFn build;
    PrStudioWindowTitleBarFn PR_NULLABLE titleBar;  // the content of a Custom title bar, or null for an empty one
    PrStudioWindowLaidOutFn PR_NULLABLE laidOut;
    PrStudioWindowDrawnFn PR_NULLABLE drawn;
    PrStudioWindowDrawStatusFn PR_NULLABLE drawStatus;
    PrStudioWindowCloseFn PR_NULLABLE close;
    PrStudioWindowTraceFn PR_NULLABLE trace;
    void* PR_NULLABLE context;
} PrStudioWindowDesc;

// Creates a window of the running Studio application `app` as `desc` describes. The window opens before its first
// frame, never during this call. Returns what prAppWindowCreate returns. On failure, `*out` is null and `close` is not
// called.
PrStatus prStudioWindowCreate(PrStudioApp* app, const PrStudioWindowDesc* desc, PrStudioWindow* PR_NULLABLE* PR_NONNULL out);

// Closes the window and frees it. During one of the window's own callbacks, the window closes once the callback
// returns.
void prStudioWindowDestroy(PrStudioWindow* PR_NULLABLE window);

// A GPU view of a window: content that the application renders on the window's device, such as a 3D view, which the
// tree shows in an embed slot (prKitEmbed). It renders into the frame's render graph as the frame's scene plays, which
// is after the round's layout, at the slot's size in target pixels in that layout, so a view follows a resize in the
// frame that lays it out. The pass that draws the tree draws the texture that it rendered over the slot. A view renders
// in a frame only if it was invalidated or its size changed, and otherwise the frame draws the texture that it rendered
// last, so a view that holds still costs no render. A portal's window draws no GPU view.
typedef struct PrStudioWindowGpuView PrStudioWindowGpuView;

// What a GPU view renders with: the device that renders the window, the frame's graph, which records the view's passes
// before the pass that draws the tree, and the slot's laid-out size in target pixels.
typedef struct PrStudioWindowRender {
    PrGpuDevice* device;
    PrGpuGraph* graph;
    PrUVec2 extent;

    // The application whose device it is, which keeps the objects that every view on the device shares
    // (prStudioAppDeviceObject), or null for a view that its host renders without one.
    PrStudioApp* PR_NULLABLE app;

    // The display's headroom, as a multiple of SDR white (PrAppDisplay::headroom), which a view keeps in what it shows.
    float headroom;
} PrStudioWindowRender;

// What a GPU view rendered: a texture of the frame's graph, and how its alpha relates to its color. The window draws
// the texture that it resolves to as a host's texture (PrTexture).
typedef struct PrStudioWindowGpuOutput {
    PrGpuGraphTexture texture;
    PrTextureAlpha alpha;
} PrStudioWindowGpuOutput;

// Adds the passes that render a GPU view to the frame's graph. Returns the texture that they render into, a texture of
// the application's that it imports into the graph, which the window holds a reference to and draws until the view
// renders again: the pass that draws the tree reads it in the accesses of shader reads, which the graph leaves it in.
// Its texels hold lib/draw's colors: extended sRGB, encoded. Returns no texture to show nothing.
typedef PrStudioWindowGpuOutput (*PrStudioWindowGpuRenderFn)(void* PR_NULLABLE context, const PrStudioWindowRender* render);

// Frees what a GPU view made on the window's device, which is lost and not yet freed. The view renders on the next
// device in the first frame that draws it there.
typedef void (*PrStudioWindowGpuLostFn)(void* PR_NULLABLE context, PrGpuDevice* device);

// The functions that render a GPU view and free what it made on a lost device, and their context, which outlives the
// view. A null `lost` means that the view keeps nothing on the device past a render.
typedef struct PrStudioWindowGpuViewDesc {
    PrStudioWindowGpuRenderFn render;
    PrStudioWindowGpuLostFn PR_NULLABLE lost;
    void* PR_NULLABLE context;
} PrStudioWindowGpuViewDesc;

// Creates a GPU view of the window, which renders in the next frame that draws it, or frees one.
PrStudioWindowGpuView* prStudioWindowGpuViewCreate(PrStudioWindow* window, const PrStudioWindowGpuViewDesc* desc);
void prStudioWindowGpuViewDestroy(PrStudioWindowGpuView* PR_NULLABLE view);

// Returns the embed slot that shows the view (prKitEmbed).
uint64_t prStudioWindowGpuViewEmbed(const PrStudioWindowGpuView* view);

// Renders the view again in the next frame that draws it, as the application asks when what the view shows changes, and
// asks for a frame.
void prStudioWindowGpuViewInvalidate(PrStudioWindowGpuView* view);

// Called on the GPU device's thread with the pixels of the window's frame that a capture took: 8-bit RGBA, encoded sRGB
// with premultiplied alpha, clamped to [0, 1]. The pixels are valid only during the call. They are empty if the frame
// could not be read.
typedef void (*PrStudioWindowCaptureFn)(void* PR_NULLABLE context, PrPixelView rgba);

// Captures the next frame that the window renders, as the GPU renders it, its GPU views included: a frame that is laid
// out when the call comes, or else the next. The frame renders into a texture of the swap chain's own and is not shown
// (prGpuSwapChainRequestCapture), and the window draws another frame after it. The frame comes whether or not the
// display shows the window, as while the display sleeps. A second request before the frame replaces the first.
void prStudioWindowCapture(PrStudioWindow* window, PrStudioWindowCaptureFn capture, void* PR_NULLABLE context);

// The Studio application and the platform's application that the window belongs to, the platform's window, and what the
// window's kit draws with, while it runs.
PrStudioApp* prStudioWindowStudioApp(const PrStudioWindow* window);
PrApp* prStudioWindowApp(const PrStudioWindow* window);
PrAppWindow* prStudioWindowAppWindow(const PrStudioWindow* window);
PrKit* prStudioWindowKit(const PrStudioWindow* window);
PrUi* prStudioWindowUi(const PrStudioWindow* window);
PrFontSet* prStudioWindowFonts(const PrStudioWindow* window);
PrTextShaper* prStudioWindowShaper(const PrStudioWindow* window);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
