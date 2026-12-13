// The image of an AVIF file, as lib/image's AVIF codec decodes it: Prax's avif suite checks it by its digest
// (avif_check.cpp), and the avif comparison checks it against libavif's (compare/av1).
//
// The codec decodes through a set of the AVIF codec alone, within the default limits and then within the working bytes
// that the image reports, and reads the stored image in its own format and each of its previews. The image is kept as
// RGBA: gray repeats in red, green and blue, and an image without alpha is opaque.

#pragma once

#include "pr/array.h"
#include "pr/byte_view.h"
#include "pr/status.h"
#include "pr/text_buffer.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

namespace avif_image {

using namespace pr;

// A decoded image: rows of RGBA samples, of 8 or 16 bits.
struct Image {
    PrUVec2 extent = {};
    uint32_t depth = 0;             // the bit depth of the coded image
    uint32_t sampleBits = 0;        // of the samples, 8 or 16
    const char* alpha = "none";     // none, straight or premultiplied
    uint32_t orientation = 0;       // as PrImageOrientation numbers it
    uint32_t previews = 0;          // that lib/image reads
    Array<uint16_t> rgba;
};

// Decodes `file` with lib/image's AVIF codec into `out`.
PrStatus decode(PrByteView file, Image* out);

// Returns a digest (XXH64) of the image: its extent, sample bits, alpha, orientation, previews and samples.
uint64_t digest(const Image& image);

// Writes `image` to `path` as a PAM file of RGBA (Netpbm, pam(5)), whose samples of more than 8 bits take two bytes,
// the most significant first. Returns false if it does not write.
bool writePam(const Image& image, const PrTextBuffer& path);

} // namespace avif_image

PR_ASSUME_NONNULL_END
