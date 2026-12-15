// AV1's tile decoding (AV1 5.11, 6.10, 8.3): the parse of a tile's symbols into the mode info, CDEF presets and loop
// restoration units of the frame state, which predicts and reconstructs each block (av1_reconstruct.h) as the syntax
// reaches it. Tile decoding covers the frames that a bitstream codes without reference to other frames, whose blocks
// predict from within the frame.

#pragma once

#include "pr/base.h"
#include "pr/status.h"

#include "av1/src/av1_cdf.h"
#include "av1/src/av1_frame.h"
#include "av1/src/av1_frame_header.h"
#include "av1/src/av1_frame_state.h"
#include "av1/src/av1_reconstruct.h"
#include "av1/src/av1_sequence.h"
#include "av1/src/av1_tables.h"
#include "av1/src/av1_tile_group.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The palettes of a block (PaletteColors): luma's colors, then U's, of which its palette sizes give the count.
struct Av1Palettes {
    uint16_t colors[2][kAv1PaletteColors];
};

// The storage of tile decoding, which it keeps from one tile to the next and from one frame to a later one that fits
// it. It holds the CDFs of the tile being decoded, the contexts that each block leaves for the blocks below it and to
// its right, and the scratch of the block being decoded.
struct Av1TileDecoder {
    Av1Cdfs cdfs;

    // The coefficient contexts of the 4x4 blocks of each plane (AboveLevelContext, AboveDcContext, LeftLevelContext and
    // LeftDcContext), by plane, by column or row of the plane. Blocks extend past the frame's edge to whole
    // superblocks, so each array has `columns` or `rows` entries, past MiCols or MiRows.
    uint8_t* PR_NULLABLE aboveLevels[3];
    uint8_t* PR_NULLABLE aboveDcs[3];
    uint8_t* PR_NULLABLE leftLevels[3];
    uint8_t* PR_NULLABLE leftDcs[3];

    // The palettes of the block that last covered each column or row of 4x4 luma blocks, whose sizes are in the mode
    // info. A palette's cache reads them from the blocks above and to the left (AV1 5.11.46, get_palette_cache).
    Av1Palettes* PR_NULLABLE abovePalettes;
    Av1Palettes* PR_NULLABLE leftPalettes;

    uint32_t columns;
    uint32_t rows;
    void* PR_NULLABLE storage;              // the one allocation that the context arrays share
    uint64_t capacity;                      // in bytes

    // The transform type of each 4x4 luma block of the superblock being decoded (TxTypes), by row and column within it.
    Av1TxType txTypes[kAv1MaxSbSize / 4][kAv1MaxSbSize / 4];

    // BlockDecoded of the superblock being decoded, by plane, row and column within it, offset by one for the border
    // above and to the left.
    bool blockDecoded[3][kAv1MaxSbSize / 4 + 3][kAv1MaxSbSize / 4 + 3];

    // ColorMapY and ColorMapUV of the block being decoded, in rows of 64 indices.
    uint8_t colorMaps[2][64 * 64];

    // The coefficients of the transform block being decoded: Quant as their levels are read, then Dequant. They hold
    // only zeros between transform blocks, as the decoder starts them.
    int32_t quant[1024];
};

// Returns the bytes of the storage that av1TileDecoderAllocate lays out for a frame of `header`.
uint64_t av1TileDecoderBytes(const PrAv1FrameHeader& header);

// Lays out the decoder's contexts for a frame of `header`, reusing their storage if it is large enough, and otherwise
// replacing it with storage that `budget` counts. Returns Limit if the storage does not fit the budget.
PrStatus av1TileDecoderAllocate(Av1TileDecoder& decoder, const PrAv1FrameHeader& header, Av1Budget& budget);

// Frees the decoder's storage and returns its bytes to `budget`.
void av1TileDecoderFree(Av1TileDecoder& decoder, Av1Budget& budget);

// Decodes `tile` of the intra frame that `sequence` and `header` describe (AV1 5.11.1, init_symbol, decode_tile and
// exit_symbol) into `state`, whose frame av1TileDecoderAllocate laid out the decoder for, and predicts and reconstructs
// its blocks through `reconstructor`. Returns InvalidData for a tile that breaks the specification, and Truncated for
// one whose symbols need more bytes than it holds.
PrStatus av1TileDecode(Av1TileDecoder& decoder, const PrAv1Tile& tile, const PrAv1SequenceHeader& sequence,
    const PrAv1FrameHeader& header, Av1FrameState& state, Av1Reconstructor& reconstructor);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
