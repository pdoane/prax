// AV1's tile groups (AV1 5.11.1, 6.10.1): the spans of a frame's tiles, which the tile decoder reads.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/status.h"

#include "av1/src/av1_frame_header.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A tile of a frame: its coded bytes, which the symbol decoder reads (AV1 8.2.2, init_symbol), and its place. Its mode
// info lies in rows [miRowStart, miRowEnd) and columns [miColStart, miColEnd).
struct Av1Tile {
    PrByteView data;
    uint32_t miRowStart;
    uint32_t miRowEnd;
    uint32_t miColStart;
    uint32_t miColEnd;
};

// Reads tile_group_obu() (AV1 5.11.1) from `payload`, the bytes of a tile group OBU's payload, or of a frame OBU's
// after its frame header, which `inFrameObu` tells. `*nextTile` is the number of the first tile that the group must
// hold, and becomes the number after its last. Writes each tile of the group to `tiles`, by tile number, which has room
// for every tile of the frame. Returns InvalidData for a tile group that breaks the specification.
PrStatus av1TileGroupRead(PrByteView payload, const Av1TileInfo& tileInfo, bool inFrameObu, uint32_t* nextTile, Av1Tile* tiles);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
