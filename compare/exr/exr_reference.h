// What compares lib/exr's decoder with OpenEXR's core library: each decoder's reading of a file, as the samples of
// every channel of every level of every part, and OpenEXR's encoders, which write the files of each compression.

#pragma once

#include "tools/suite/exr/exr_image.h"

PR_ASSUME_NONNULL_BEGIN

namespace exr {

// OpenEXR's decode of the file through its core library: every chunk of every level of every part that is not deep
// data. Returns false if it refuses the file. A part whose chunks it refuses is not decoded.
bool referenceImage(PrByteView file, Image* out);

// The comparison of two decodes of a file: the samples that both hold, those that differ, and those that lib/exr's
// first level does not hold, outside the display window.
struct Comparison {
    uint64_t compared = 0;
    uint64_t differ = 0;
    uint64_t outside = 0;
    bool shapes = true;         // false if the decodes have different parts, levels or planes
};

// Compares lib/exr's decode of a file with OpenEXR's.
Comparison compare(const Image& prax, const Image& reference);

// Decodes every level of every part of the file with OpenEXR into planes of each channel, as a program would. What a
// timing measures, beside lib/exr's praxDecode.
bool referenceDecode(PrByteView file, Array<uint8_t>* scratch);

// The layouts that OpenEXR's encoder writes: scan lines, or tiles of 64 by 64 pixels, of one level or with a mip chain
// or a rip map rounded down.
enum {
    Layout_ScanLines,
    Layout_Tiles,
    Layout_MipTiles,
    Layout_RipTiles,
};
typedef uint8_t Layout;

// Encodes the first level of the first part of `image` with its planes' channels, as a file of one part of `layout` in
// `compression`, a value of the file format's compression attribute, whose windows start at the origin. Each further
// level of a tiled layout is the first level sampled at every second pixel across and down. Returns an empty array if
// OpenEXR refuses to write it.
Array<uint8_t> encode(const Image& image, uint32_t compression, Layout layout);

} // namespace exr

PR_ASSUME_NONNULL_END
