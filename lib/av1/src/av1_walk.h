// A walk over the frames of AV1 temporal units (AV1 7.5): the OBUs of the chosen operating point, each frame's header
// and tiles, and the reference frames that the headers read, which the walk keeps from one temporal unit to the next.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/raw_array.h"
#include "pr/status.h"

#include "av1/src/av1_frame.h"
#include "av1/src/av1_frame_header.h"
#include "av1/src/av1_obu.h"
#include "av1/src/av1_sequence.h"
#include "av1/src/av1_tile_group.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A walk over frames. Its sequence header is the last that it read, and its frame the last that av1WalkNext gave:
// `references` are the reference frames before that frame, which the next call updates with it.
struct Av1Walk {
    Av1Budget* PR_NULLABLE budget;      // which counts the tiles, if not null

    PrAv1SequenceHeader sequence;
    bool hasSequence;
    uint32_t operatingPoint;            // that the walk chooses (AV1 6.4.1)
    uint32_t operatingPointIdc;         // of the operating point, once a sequence header gives it
    Av1References references;

    // The frame: its header, the OBU that holds the header and where that OBU starts in the temporal unit's bytes, and
    // its tiles, by tile number, which a header that shows an existing frame has none of.
    PrAv1FrameHeader header;
    Av1ObuHeader headerObu;
    size_t headerOffset;
    RawArray<PrAv1Tile> tiles;
    bool pendingUpdate;                 // the frame's update of `references` is still to be applied

    // The position of the walk in the configuration OBUs, and then the temporal unit's.
    Av1ObuReader config;
    Av1ObuReader obus;
    bool seenFrameHeader;               // SeenFrameHeader: a frame header has been read, and not all of its tiles
    uint32_t nextTile;                  // the number of the next tile of the frame
};

// Begins a temporal unit `obus`, after the configuration OBUs in `config`, as prAv1DecoderDecode takes them, of the
// operating point `operatingPoint`. The walk reads `config` only while it holds no sequence header, so that the last
// one that the bitstream gives governs the units after it. Applies the last frame's update of the references first.
void av1WalkBegin(Av1Walk& walk, PrByteView config, PrByteView obus, uint32_t operatingPoint);

// Reads the temporal unit's next frame of the operating point: its header and all of its tiles, or a header that shows
// an existing frame. Returns NotFound past the temporal unit's last frame, Truncated if the unit ends inside a frame,
// InvalidState for a frame that predicts from a slot that holds no frame, as one does where the walk starts after the
// frames that it predicts from, InvalidData for OBUs that break the specification or an operating point that the
// sequence header does not have, and Limit if the tiles do not fit the budget.
PrStatus av1WalkNext(Av1Walk& walk);

// Forgets the reference frames, as where a walk resumes at another place in a bitstream.
void av1WalkForget(Av1Walk& walk);

// Frees what the walk holds.
void av1WalkFree(Av1Walk& walk);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
