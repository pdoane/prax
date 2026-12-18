// The JBIG2 codec: lib/jbig2's decoder (pr/jbig2.h) as a member of an image codec set.

#pragma once

#include "pr/base.h"
#include "pr/image.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates a codec that decodes JBIG2 files (.jb2, .jbig2), of the type image/x-jbig2, and encodes nothing. An image is
// the file's first page, which decodes to 8-bit gray: black 0 and white 255. The codec has no state of its own, so one
// codec serves every thread.
PrImageCodec* prImageJbig2Create(void);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
