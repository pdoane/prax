// An OpenEXR file decoded as the samples of every channel of every level of every part, in the form that the file
// stores them: lib/exr's decode, which Prax's exr suite digests (exr_check.cpp), and which the exr comparison
// (compare/exr) compares with OpenEXR's.

#pragma once

#include "pr/array.h"
#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/status.h"
#include "pr/string.h"

PR_ASSUME_NONNULL_BEGIN

namespace exr {

using namespace pr;

// The samples of one channel of a level, as the file stores them: `width` by `height` samples of `sampleBytes` each,
// row after row, from the level's first pixel. A sample covers `xSampling` by `ySampling` pixels. The channel's name,
// its pixel type as the channel list gives it, and its pLinear are those of the file.
struct Plane {
    String name;
    uint32_t pixel = 1;
    bool linear = false;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t sampleBytes = 0;
    uint32_t xSampling = 1;
    uint32_t ySampling = 1;
    Array<uint8_t> samples;
};

// A level of a part: where its first pixel is, which is the data window's first pixel, its extent, and its planes by
// channel, in the order of the channel list.
struct Level {
    int32_t x = 0;
    int32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    Array<Plane> planes;
};

// A part of a file: its display window's first pixel and extent, its compression, and its levels, in the order that
// lib/exr numbers them: a mip chain's from the largest, and a rip map's by rows of widths for each height.
struct Part {
    int32_t displayX = 0;
    int32_t displayY = 0;
    uint32_t displayWidth = 0;
    uint32_t displayHeight = 0;
    uint32_t compression = 0;
    bool decoded = true;        // false for a part that the decoder refuses
    bool deep = false;          // the part holds deep data
    Array<Level> levels;
};

// A file's parts.
struct Image {
    Array<Part> parts;
};

// Returns the number of lines from `y` through `y + height - 1` that a channel of `sampling` has samples on.
uint32_t sampledLines(int64_t y, int64_t height, int64_t sampling);

// lib/exr's decode of the file, each channel read in the form that it is stored in. Its first level holds only the
// samples of the data window that lie in the display window, and the rest are zero. Returns the status of the open or
// of the first read that fails, other than Truncated.
PrStatus praxImage(PrByteView file, Image* out);

// Decodes every level of every part of the file with lib/exr into the image's own format, as a program would. What a
// timing measures.
PrStatus praxDecode(PrByteView file, Array<uint8_t>* scratch);

// Returns a digest (XXH64) of everything that the decode holds: each part's windows, compression and levels, each
// level's planes, and their samples.
uint64_t digest(const Image& image);

} // namespace exr

PR_ASSUME_NONNULL_END
