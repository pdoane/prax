// The AVIF codec: lib/heif's images whose pictures lib/av1 decodes (pr/heif.h, pr/av1.h), as a member of an image codec
// set.

#pragma once

#include "pr/base.h"
#include "pr/image.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates a codec that decodes the primary image of an AVIF file (AV1 Image File Format), of the type image/avif, and
// encodes nothing. The primary image is an AV1 image, or a grid of them, and an image sequence shows its primary image
// too. An AV1 image decodes the operating point that its a1op property selects, or the first, and shows the first frame
// of it that its temporal unit shows, which must be the layer that its lsel property names. An image decodes to R'G'B',
// or gray if its AV1 is monochrome, of 8 bits if its AV1 is and of 16 otherwise. Its alpha is its alpha auxiliary
// image's, straight or premultiplied as the file says. Its color is the space that its ICC profile or its code points
// name, or else its ICC profile. Its extent is its clean aperture, and its orientation composes its rotation and
// mirror. Its thumbnails that show it in the same orientation are its previews. The codec has no state of its own, so
// one codec serves every thread.
PrImageCodec* prImageAvifCreate(void);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
