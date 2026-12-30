// Surfaces: the native objects that a device presents to, such as a window's view, and the immersive sessions that make
// the surfaces of a headset's displays. A surface names its object by kind, so that a library that makes surfaces, such
// as lib/app or a session, and a library that presents to them, such as lib/gpu, need not know each other.
//
// An immersive session runs frames in the order of OpenXR's: the session waits for the compositor to want a frame,
// begins it, and says where the frame's views are at the time that it shows (prSurfaceSessionFrameBegin). The
// application draws the views to the session's surface, through a swap chain of its device, presents, submits its work,
// and ends the frame (prSurfaceSessionFrameEnd).

#pragma once

#include "pr/base.h"
#include "pr/clock.h"
#include "pr/geom.h"
#include "pr/status.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The kinds of native surface.
enum {
    PrSurfaceKind_NsView,       // `handle` is an NSView
    PrSurfaceKind_UiView,       // `handle` is a UIView whose layer is a CAMetalLayer

    // `handle` points to the cp_drawable_t of the frame that a CompositorServices session has begun, which the session
    // sets for each frame (pr/surface_compositor_services.h).
    PrSurfaceKind_CompositorServices,

    PrSurfaceKind_Hwnd,         // `handle` is a Win32 window's HWND

    // `handle` is the ID of a web page element, as a NUL-terminated string. If the element is a canvas, a swap chain
    // draws into it. Otherwise the swap chain adds a canvas that fills the element, and removes it when the swap chain
    // is destroyed. The swap chain looks up the ID when it is created.
    PrSurfaceKind_HtmlElement,

    PrSurfaceKind_Xcb,           // `handle` points to a PrSurfaceXcb
    PrSurfaceKind_Wayland,       // `handle` points to a PrSurfaceWayland

    // `handle` is an ANativeWindow. A swap chain keeps it alive, so while one presents to it, no new window has its
    // address.
    PrSurfaceKind_AndroidWindow,
};
typedef uint8_t PrSurfaceKind;

// A native surface. `kind` says which native object `handle` is. The handle is null for a window that has no surface
// yet, or none for now.
typedef struct PrSurface {
    PrSurfaceKind kind;
    void* handle;

    // For an AndroidWindow, true if its layer says the brightness of colors in extended range
    // (SurfaceControl.Transaction's setExtendedRangeBrightness), on a display that shows more than sRGB. The window's
    // owner knows it, and Android lists the formats of extended range for every window. A swap chain presents HDR and
    // wide gamut to such a window alone.
    bool extendedRange;
} PrSurface;

// An X11 window, by the xcb connection that made it. The window's owner keeps the description as long as the window.
typedef struct PrSurfaceXcb {
    void* connection;           // the xcb_connection_t
    uint32_t window;            // the xcb_window_t
} PrSurfaceXcb;

// A Wayland surface, by the display that it belongs to. The surface's owner keeps the description as long as the
// surface.
typedef struct PrSurfaceWayland {
    void* display;              // the wl_display
    void* surface;              // the wl_surface
} PrSurfaceWayland;

// ---------------------------------------------------------------------------------------------------------------------
// Immersive sessions

// A session on an immersive display: its compositor, the surface that frames are drawn to, and the positions of the
// viewer's eyes. Created by prSurfaceSessionCreate (pr/surface_select.h) or by a backend's constructor.
typedef struct PrSurfaceSession PrSurfaceSession;

// What a session runs over, and the depth of its frames.
typedef struct PrSurfaceSessionDesc {
    // The native object that the session runs over, which the host of the immersive space gives, as the backend's
    // header says.
    void* PR_NULLABLE native;

    // The distances in meters from the viewer to the near and the far planes of the views' projections, which the
    // compositor also reprojects the frame's depth with. Not named near and far: Windows' headers define those two
    // words away (minwindef.h), which would empty these declarations in any file that includes windows.h first.
    float nearDistance;
    float farDistance;

    // The clock that the frames' times are on (PrSurfaceFrame), which must outlive the session.
    const PrClock* clock;
} PrSurfaceSessionDesc;

// Whether a session shows frames.
enum {
    PrSurfaceSessionState_Paused,   // the compositor shows nothing of the session's, and wants no frames until it runs
    PrSurfaceSessionState_Running,
    PrSurfaceSessionState_Ended,    // the session shows nothing again, and the application destroys it
};
typedef uint8_t PrSurfaceSessionState;

// The most views that a frame has.
enum { kPrSurfaceMaxViews = 4 };

// Where one view of a frame looks from. The world's space is the session's: y up, in meters, from an origin that the
// system chose when the session began. A view's space has x right, y up and z toward the viewer.
typedef struct PrSurfaceView {
    PrMatrix4 view;         // from the world's space to the view's
    PrMatrix4 projection;   // from the view's space to clip space, with y up, and depth from 1 at near to 0 at far
} PrSurfaceView;

// A frame that a session began: when the compositor shows it, and its views, as a device's frame of the session's
// surface numbers them.
typedef struct PrSurfaceFrame {
    PrClockTime time;       // when the frame shows, on the session's clock (PrSurfaceSessionDesc)
    uint8_t viewCount;
    PrSurfaceView views[kPrSurfaceMaxViews];
} PrSurfaceFrame;

// Destroys the session. A device's swap chain over its surface is destroyed first.
void prSurfaceSessionDestroy(PrSurfaceSession* PR_NULLABLE session);

// Returns the surface that the session's frames are drawn to, which lives as long as the session.
PrSurface prSurfaceSessionSurface(const PrSurfaceSession* session);

// Returns whether the session shows frames.
PrSurfaceSessionState prSurfaceSessionState(const PrSurfaceSession* session);

// Waits until the compositor wants the next frame, while the session is paused too, and begins it: the session's
// surface then holds the frame, for a device to acquire. Writes when the frame shows, and where its views are then, as
// they are best predicted when the call returns, so an application reads its input after the call. Returns Lost, and
// begins nothing, once the session has ended.
PrStatus prSurfaceSessionFrameBegin(PrSurfaceSession* session, PrSurfaceFrame* out);

// Ends the frame that the session began, once the work that draws it has been submitted after its present.
void prSurfaceSessionFrameEnd(PrSurfaceSession* session);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
