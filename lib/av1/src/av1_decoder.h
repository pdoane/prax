// The decoding of an AV1 temporal unit (AV1 7.2): the walk over its OBUs, and the pipeline that turns the frame that it
// shows into a picture.
//
// A frame passes through these stages in the order of the decode frame wrapup process (AV1 7.4) and the output process
// (AV1 7.18), each of which reads the headers and the frame state:
// - Tile decoding (AV1 5.11, 8.2, 8.3) reads each tile's symbols, stores each block's mode info in the frame state,
//   predicts each block (AV1 7.11.2) and adds its reconstructed residual (AV1 7.12, 7.13) into `current`.
// - The loop filter (AV1 7.14) filters `current` in place.
// - CDEF (AV1 7.15) filters `current` in place.
// - Upscaling (AV1 7.16) writes a frame of its own from the frame before it.
// - Loop restoration (AV1 7.17) filters the frame before it in place. At the boundaries of its stripes it reads rows
//   of the loop filtered `current`, upscaled, which it keeps in `boundaries` before CDEF overwrites them.
// - Film grain synthesis (AV1 7.18.3) adds grain to the frame before it in place, which is then the picture that the
//   decoder shows.
//
// A stage runs only if it would change its input: the loop filter if the frame has a luma level, CDEF if a preset has a
// strength that is not zero, upscaling if the frame uses superres, loop restoration if a plane has a restoration type,
// and film grain synthesis if the frame applies grain to a plane. A stage that does not run passes its input on. Each
// stage that writes a frame of its own allocates it with av1FrameAllocate from the decoder's budget, and `output` is
// the frame that the last stage leaves.

#pragma once

#include "pr/av1.h"
#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/raw_array.h"
#include "pr/status.h"

#include "av1/src/av1_film_grain.h"
#include "av1/src/av1_frame.h"
#include "av1/src/av1_frame_header.h"
#include "av1/src/av1_frame_state.h"
#include "av1/src/av1_restoration.h"
#include "av1/src/av1_sequence.h"
#include "av1/src/av1_tile_decoder.h"
#include "av1/src/av1_tile_group.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The scratch storage of the stages that need it, which run one at a time.
union Av1StageScratch {
    Av1RestorationScratch restoration;
    Av1FilmGrainScratch filmGrain;
};

// A decoder: the headers of the frame that it decodes, the frame's tiles, and the storage of its stages, which it keeps
// from one decode to the next.
struct Av1Decoder {
    PrAv1Limits limits;
    Av1Budget budget;

    // The sequence header that the last decode read, and the operating_point_idc of the operating point it chose.
    Av1SequenceHeader sequence;
    bool hasSequence;
    uint32_t operatingPointIdc;

    Av1FrameHeader header;
    uint8_t spatialId;                  // spatial_id of the OBUs of the frame that `header` describes
    RawArray<Av1Tile> tiles;            // by tile number, of the frame that `header` describes

    Av1TileDecoder tileDecoder;
    Av1FrameState state;
    Av1Frame current;                   // CurrFrame: the frame that prediction and reconstruction write
    Av1Frame upscaled;                  // UpscaledCdefFrame: the frame that upscaling writes
    Av1Frame boundaries;                // the rows of UpscaledCurrFrame that loop restoration reads
    Av1StageScratch* PR_NULLABLE scratch;
    const Av1Frame* PR_NULLABLE output; // the frame that the last stage wrote, or null before a frame decodes
};

// Frees what the decoder holds.
void av1DecoderReset(Av1Decoder& decoder);

// Returns the most bytes that a decoder holds to decode a frame of `sequence`: its own state, and the storage of every
// stage at the sequence's largest frame. A decoder holds the storage of one frame, whatever it decoded before.
uint64_t av1DecoderWorkingBytes(const Av1SequenceHeader& sequence);

// Decodes the first frame that `obus` shows, after the configuration OBUs in `config`, as prAv1DecoderDecode does.
PrStatus av1DecoderDecode(Av1Decoder& decoder, PrByteView config, PrByteView obus, uint32_t operatingPoint);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
