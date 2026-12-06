// The web media codec: plays a resource in a web page's video element, and hands out the page's images of it as frames.
//
// A decoder plays its resource muted and looping, and follows the times that it is asked for, seeking when a requested
// time is far from the video's current position. A frame is a page image and has no pixels in memory. A frame's picture
// fills a texture by drawing the image into the texture's canvas (PrTextureSourceFlag_FillsTextures), so it needs a
// device whose passes draw into canvases (PrGpuNativeTargetKind_Canvas). The resource's metadata comes from a codec
// that the caller supplies, such as Prax's own, because the page reports a video's metadata only after it has loaded.

#pragma once

#include "pr/base.h"
#include "pr/media.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates a codec that decodes resources through the page's video element, and reads their metadata with `metadata`.
// The codec takes ownership of `metadata` and destroys it with itself. Without `metadata`, a resource's metadata is
// whatever the page reports. Returns null, and destroys `metadata`, if the program is not running in a web page.
PrMediaCodec* PR_NULLABLE prMediaWebCreate(PrMediaCodec* PR_NULLABLE metadata);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
