// The state that a frame of the browser's window draws, and whether a frame would show what the window already shows.

#pragma once

#include "pr/app_display.h"
#include "pr/app_pointers.h"
#include "pr/app_user_preferences.h"
#include "pr/base.h"
#include "pr/layout_compositor.h"
#include "pr/vec.h"

#include <stdint.h>

PR_ASSUME_NONNULL_BEGIN

namespace browser {

// What a frame finds changed since the frame before it, beyond what its state (FrameState) holds.
enum {
    FrameChangeFlag_Compositor = 1u << 0, // the window's compositor would show what its last frame did not
    FrameChangeFlag_Image = 1u << 1,      // an image arrived, or an image that plays is due to show another picture
    FrameChangeFlag_Capture = 1u << 2,    // a capture of the frame was asked for, which only a rendered frame answers
};
typedef uint8_t FrameChangeFlags;

// The state that a frame of the window draws, apart from what its compositor shows. The frame asks the compositor
// whether that changed, and reports what changed as FrameChangeFlags.
struct FrameState {
    PrVec2 extent{};                    // the window's extent, in px
    PrAppDisplay display = prAppDisplayDefault();
    PrAppUserPreferences preferences = prAppUserPreferencesDefault();
    PrAppPointers pointers = prAppPointersDefault();
    bool occluded = false;              // true if no part of the window was visible (see frameShowsSame)
    uint64_t textureGeneration = 0;     // the texture cache's generation (prTextureCacheGeneration)

    // The window's compositor, or null before it has one. `showsPage` is true if the window shows a page in the page's
    // box, which is at `pageOrigin` and of `pageExtent` in the window's target pixels, at the tab's `zoom`.
    const PrLayoutCompositor* PR_NULLABLE compositor = nullptr;
    bool showsPage = false;
    PrIVec2 pageOrigin{};
    PrUVec2 pageExtent{};
    float zoom = 1;
};

// Returns true if a frame of `next` would show the pixels that the window shows, so that the window may render nothing
// and keep them. `shown` is the state of the frame whose rendering the window shows, or null if it shows none that it
// can keep, as before its first frame or after a frame that did not reach the window. `changes` are what the frame
// found changed since that frame.
//
// The platform need not keep the pixels of an occluded window. So `shown->occluded` is true if the window was occluded
// at that frame or at any frame since, and the first frame in which the window is visible again renders. A frame of an
// occluded window shows nothing, and keeps the pixels if nothing else changed.
bool frameShowsSame(const FrameState* PR_NULLABLE shown, const FrameState& next, FrameChangeFlags changes);

} // namespace browser

PR_ASSUME_NONNULL_END
