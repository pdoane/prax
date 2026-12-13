// What the image codecs share as they adapt the format libraries: the recognition of an image by its signature, the
// bound on the whole input of an image, and the meaning of the color code points that several formats carry.

#pragma once

#include "pr/base.h"
#include "pr/blob.h"
#include "pr/color.h"
#include "pr/image.h"
#include "pr/image_backend.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Recognizes an image by its first `signatureBytes` bytes, which `hasSignature` checks, as a codec's `recognizeFn`
// does: More until the prefix holds them, unless it holds every byte of the image.
PrImageRecognition imageRecognizeSignature(PrByteView prefix, bool complete, uint64_t signatureBytes,
    bool (*hasSignature)(PrByteView bytes), uint64_t* needed);

// Returns Limit if `bytes`, the whole input of an image, which its reader keeps, and the `readerBytes` that the reader
// holds besides exceed the working limit.
PrStatus imageCheckBytes(const PrBlob* bytes, const PrImageLimits& limits, uint64_t readerBytes);

// Opens `part`, bytes within `container`'s, with `decoder`, as an image of its own, such as one that a container format
// embeds. The decoder reads a slice of the container's blob, without a copy.
PrStatus imageOpenPart(PrImageDecoder* decoder, const PrBlob* container, PrByteView part, const PrImageLimits* limits);

// Returns the space that the code points of Rec. ITU-T H.273 name: colour primaries, transfer characteristics, matrix
// coefficients and the full-range flag. Only RGB at full range names a space. Returns PrColorSpace_Count for code
// points that name none of PrColorSpace, as for narrow range or YCbCr.
PrColorSpace imageCicpSpace(uint8_t primaries, uint8_t transfer, uint8_t matrix, uint8_t fullRange);

// Returns the space that the cicp tag of the ICC profile names (ICC.1 v4.4), or PrColorSpace_Count.
PrColorSpace imageProfileCicpSpace(PrByteView profile);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
