// The state of a frame that its decoding stages share: the mode info that tile decoding stores for each 4x4 block, and
// which prediction, reconstruction, the loop filter and CDEF read; the CDEF preset of each 64x64 block; and the
// coefficients of each loop restoration unit.

#pragma once

#include "pr/base.h"
#include "pr/status.h"

#include "av1/src/av1_frame.h"
#include "av1/src/av1_frame_header.h"
#include "av1/src/av1_tables.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A motion vector, in eighths of a sample. Intra block copy predicts from its own frame by one.
struct Av1Mv {
    int16_t row;
    int16_t col;
};

// What the specification stores for each 4x4 block of luma samples as decode_block() (AV1 5.11.5) finishes a block:
// MiSizes, SegmentIds, YModes, UVModes, Skips, IsInters, TxSizes, InterTxSizes and PaletteSizes at the block's
// position, in 8 bytes. A frame without references decodes every block with RefFrames of INTRA_FRAME and NONE, which
// are not stored. Nor are DeltaLFs, which only a frame that codes them keeps (Av1FrameState's deltaLfs). A palette's
// colors are not stored here: the tile decoder keeps those of the blocks above and to the left, which are the only ones
// that a palette's cache reads (AV1 5.11.46). Nor are Mvs, which only a block that copies from the frame reads, of the
// blocks that copy (Av1FrameState's blockCopyMvs).
struct Av1ModeInfo {
    Av1BlockSize blockSize;
    Av1PredictionMode yMode;
    Av1PredictionMode uvMode;
    Av1TxSize txSize;                   // TxSizes: the block's luma transform size
    Av1TxSize interTxSize;              // InterTxSizes: the luma transform that covers the 4x4 block
    uint8_t segmentId : 3;
    uint8_t skip : 1;
    uint8_t isInter : 1;                // the block is copied from its own frame (intra block copy)
    uint8_t paletteSizes[2];            // by plane type: luma, then chroma
};
static_assert(sizeof(Av1ModeInfo) == 8, "a 4x4 block's mode info is a 64-bit word");
static_assert(kPrAv1MaxSegments <= 8, "a segment fits the mode info's three bits");

// The Wiener filter or self-guided filter of a loop restoration unit (AV1 5.11.58, 6.10.41).
struct Av1RestorationUnit {
    PrAv1RestorationType type;          // LrType: none, Wiener or self-guided
    uint8_t sgrSet;                     // LrSgrSet
    int8_t wiener[2][kAv1WienerCoeffs]; // LrWiener, by pass: vertical, then horizontal
    int16_t sgrXqd[2];                  // LrSgrXqd
};

// The bytes past the last row of a plane's transform extents for the loop filter.
constexpr uint32_t kAv1LoopFilterTxSlack = 32;

// The extents of a transform as the loop filter reads them: the log2 of its width in 4x4 blocks in the low 4 bits, and
// of its height in the high 4, so that a 4x4 transform's are zero.
inline uint8_t av1LoopFilterTxExtents(Av1TxSize txSize) {
    return uint8_t((kAv1TxWidthLog2[txSize] - 2u) | (kAv1TxHeightLog2[txSize] - 2u) << 4);
}

// The shared state of one frame's decoding. Its arrays are laid out in rows, and keep their storage for a later frame
// that fits them.
struct Av1FrameState {
    uint32_t miCols;                    // MiCols, the stride of modeInfo
    uint32_t miRows;                    // MiRows
    Av1ModeInfo* PR_NULLABLE modeInfo;

    // DeltaLFs of each 4x4 block, in rows of miCols, if the frame codes them (delta_lf_present), and otherwise null:
    // each is then zero.
    int8_t (*PR_NULLABLE deltaLfs)[kAv1FrameLfCount];

    // Mvs[ 0 ] of each 4x4 block that copies from the frame (IsInters), in rows of miCols; a frame without references
    // has no second. The entries of other blocks are undefined.
    Av1Mv* PR_NULLABLE blockCopyMvs;

    // The extents of the transform of each plane's 4x4 blocks that the loop filter reads (LoopfilterTxSizes), by plane,
    // at the plane's subsampling of the mode info grid, as av1LoopFilterTxExtents gives them. Each row is miCols long,
    // and kAv1LoopFilterTxSlack bytes follow the last, which vectors read past it.
    uint8_t* PR_NULLABLE loopFilterTxExtents[3];

    // The CDEF preset of each 64x64 block (cdef_idx), or -1 if it has none.
    uint32_t cdefCols;
    uint32_t cdefRows;
    int8_t* PR_NULLABLE cdefIndices;

    // The loop restoration units of each plane, by plane (AV1 5.11.57).
    uint32_t restorationCols[3];
    uint32_t restorationRows[3];
    Av1RestorationUnit* PR_NULLABLE restorationUnits[3];

    void* PR_NULLABLE storage;          // the one allocation that the arrays share
    uint64_t capacity;                  // in bytes
};

// Returns the number of loop restoration units that span `frameSize` samples, of `unitSize` samples each (AV1 5.11.57,
// count_units_in_frame).
uint32_t av1RestorationUnitCount(uint32_t unitSize, uint32_t frameSize);

// Returns the bytes of the storage that av1FrameStateAllocate lays out for a frame of `header` and `color`.
uint64_t av1FrameStateBytes(const PrAv1FrameHeader& header, const PrAv1ColorConfig& color);

// Lays out the state for a frame of `header` and `color`, reusing its storage if it is large enough, and otherwise
// replacing it with storage that `budget` counts. The mode info is left as it is: decoding writes each block's before
// it reads it. Sets each CDEF preset to -1, and each restoration unit to none. Returns Limit if the storage does not
// fit the budget.
PrStatus av1FrameStateAllocate(Av1FrameState& state, const PrAv1FrameHeader& header, const PrAv1ColorConfig& color,
    Av1Budget& budget);

// Frees the state's storage and returns its bytes to `budget`.
void av1FrameStateFree(Av1FrameState& state, Av1Budget& budget);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
