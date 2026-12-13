// The cases of the av1 suite, as lib/av1 decodes them: the AV1 images of AVIF files and the frames of AV1 test vectors
// in IVF files. Prax's av1 suite checks lib/av1's pictures by their MD5s (av1_check.cpp), and the av1 comparison checks
// them against dav1d's (compare/av1), which reads the cases as this does.
//
// A case is a file and an ID: an AV1 image item's ID in an AVIF file, or a frame's index, from zero, in an IVF file.
// lib/av1 decodes the temporal unit of the case alone, with the configuration OBUs that the file carries beside it: an
// AVIF image's av1C, or the sequence header of a vector's first temporal unit if the frame's unit has none.

#pragma once

#include "pr/array.h"
#include "pr/av1.h"
#include "pr/blob.h"
#include "pr/byte_view.h"
#include "pr/heif.h"
#include "pr/status.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

namespace av1_case {

using namespace pr;

// The names of the planes, in order.
extern const char* PR_NONNULL const kPlaneNames[3];

// A decoded picture, in the form that pictures are digested and compared in: planes of packed rows of samples.
struct Picture {
    PrUVec2 extent = {};            // of the luma plane
    uint8_t bitDepth = 0;
    bool monochrome = false;
    PrUVec2 subsampling = {};
    uint32_t planeCount = 0;
    PrUVec2 extents[3] = {};
    Array<uint16_t> planes[3];
};

// The extent of a chroma plane of a luma plane of `extent`, subsampled by `subsampling` (AV1 7.2), which rounds up.
PrUVec2 chromaExtent(PrUVec2 extent, PrUVec2 subsampling);

// Appends the MD5 of the picture to `out`, as libaom's tests compute a frame's (test/md5_helper.h): the rows of Y, U
// and V at the shown extent, each sample one byte at 8 bits and two, little-endian, above. libaom gives a monochrome
// frame chroma planes of the middle value, at the extent of 4:2:0, and hashes them too.
void appendMd5(const Picture& picture, PrTextBuffer* out);

// Writes the planes of the picture to `directory` as PGM files named for `decoder`, as prax.Y.pgm, and appends each
// path to `out`. Returns false if a file does not write.
bool dumpPlanes(const Picture& picture, PrStringView directory, const char* decoder, PrTextBuffer* out);

// What a case decodes: the temporal units up to the case's, in order, the last of which lib/av1 decodes with the
// configuration OBUs, and whether the file is a test vector. The views are of the file's bytes, or of the HEIF that it
// holds.
struct Source {
    PrTextBuffer bytes = {};
    PrHeif* PR_NULLABLE heif = nullptr;
    const PrBlob* PR_NULLABLE data = nullptr;
    Array<PrByteView> units;
    PrByteView config = {};
    bool vector = false;
};

// Releases what the source holds, and empties it.
void sourceReset(Source* source);

// Reads case `id` of the file at `path` into `out`.
PrStatus sourceRead(const char* path, uint32_t id, Source* out);

// Decodes the source's case with lib/av1 into `out`.
PrStatus decode(const Source& source, Picture* out);

// Writes a line of JSON for each file: {"ids": [the IDs of its cases]}, or {"error": the status that reading it failed
// with}.
void writeIds(int count, char* PR_NONNULL* PR_NONNULL paths);

// Returns the decimal number that `text` starts with.
uint32_t parseId(const char* text);

} // namespace av1_case

PR_ASSUME_NONNULL_END
