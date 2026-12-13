// The cases of the av1 benchmark (av1_bench.cpp) and of the av1 speed comparison (compare/av1/av1_speed.cpp): a file's
// AV1 frames, from an AVIF file, every tile of its primary image if it is a grid, or from an IVF file, its first frame,
// a key frame.

#pragma once

#include "pr/array.h"
#include "pr/blob.h"
#include "pr/byte_view.h"
#include "pr/heif.h"
#include "pr/status.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

namespace av1_cases {

using namespace pr;

// An AV1 frame that a case decodes: the configuration OBUs that the container carries beside it, which may be empty,
// and the temporal unit that codes it.
struct Frame {
    PrByteView config;
    PrByteView unit;
};

// A case: the file's bytes, and the frames that its image decodes from, which view them or the HEIF's blobs.
struct Case {
    PrTextBuffer bytes = {};
    PrStringView name;
    bool avif = false;
    PrHeif* PR_NULLABLE heif = nullptr;
    Array<const PrBlob*> blobs;
    Array<Frame> frames;
};

// Reads the case of the file at `path` into `out`.
PrStatus caseRead(const char* path, Case* out);

// Releases what the case holds, and empties it.
void caseReset(Case* source);

} // namespace av1_cases

PR_ASSUME_NONNULL_END
