// The drawing of an immersive space that a SwiftUI application owns, on visionOS: a session of lib/surface over the
// space's layer renderer, whose frames a device of lib/gpu draws.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Draws the space of `layerRenderer`, a cp_layer_renderer_t, on the calling thread, and returns once the space closes.
void embedImmersiveRun(void* layerRenderer);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
