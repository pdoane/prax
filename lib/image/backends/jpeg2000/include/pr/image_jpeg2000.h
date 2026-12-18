// The JPEG 2000 codec: lib/jpeg2000's decoder (pr/jpeg2000.h) as a member of an image codec set.

#pragma once

#include "pr/base.h"
#include "pr/image.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates a codec that decodes JPEG 2000 images (.jp2, .jpx, .j2k, .j2c), of the type image/jp2, JP2 and JPX files and
// codestreams alone, and encodes nothing. An image decodes to 8 or 16 bits a sample, gray, RGB or CMYK as its color
// space has it, with its alpha channel if it has one. A codestream alone is gray of one component, gray and alpha of
// two, RGB of three, and RGB and alpha of four or more. The codec has no state of its own, so one codec serves every
// thread.
PrImageCodec* prImageJpeg2000Create(void);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
