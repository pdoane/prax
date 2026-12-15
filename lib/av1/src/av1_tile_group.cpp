// AV1's tile groups.

#include "av1/src/av1_tile_group.h"

#include "av1/src/av1_bits.h"

namespace pr_impl {

PrStatus av1TileGroupRead(PrByteView payload, const PrAv1TileInfo& tileInfo, bool inFrameObu, uint32_t* nextTile,
        PrAv1Tile* tiles) {
    Av1BitReader reader = av1BitReaderCreate(payload);
    const uint32_t tileCount = tileInfo.cols * tileInfo.rows;
    uint32_t start = 0;
    uint32_t end = tileCount - 1;
    // tile_start_and_end_present_flag, which a frame OBU's tile group does not set, as it holds every tile (AV1
    // 6.10.1).
    if (tileCount > 1 && av1BitsReadFlag(reader)) {
        if (inFrameObu)
            return PrStatus_InvalidData;
        const uint32_t tileBits = tileInfo.colsLog2 + tileInfo.rowsLog2;
        start = av1BitsRead(reader, tileBits);
        end = av1BitsRead(reader, tileBits);
    }
    if (!av1BitsByteAlign(reader) || reader.overrun || start != *nextTile || end < start || end >= tileCount)
        return PrStatus_InvalidData;
    PrByteView rest = av1BitsRest(reader);
    for (uint32_t tile = start; tile <= end; ++tile) {
        size_t size = rest.size;
        size_t at = 0;
        if (tile != end) {
            if (rest.size < tileInfo.tileSizeBytes)
                return PrStatus_InvalidData;
            uint32_t sizeMinus1 = 0;
            for (uint32_t i = 0; i < tileInfo.tileSizeBytes; ++i)
                sizeMinus1 |= uint32_t(rest.data[i]) << (8 * i);
            at = tileInfo.tileSizeBytes;
            size = size_t(sizeMinus1) + 1;
            if (size > rest.size - at)
                return PrStatus_InvalidData;
        }
        // A tile's data holds at least the trailing bit that ends its symbols (AV1 8.2.4).
        if (size == 0)
            return PrStatus_InvalidData;
        const uint32_t row = tile / tileInfo.cols;
        const uint32_t col = tile % tileInfo.cols;
        tiles[tile] = PrAv1Tile{
            .data = {rest.data + at, size},
            .miRowStart = tileInfo.miRowStarts[row],
            .miRowEnd = tileInfo.miRowStarts[row + 1],
            .miColStart = tileInfo.miColStarts[col],
            .miColEnd = tileInfo.miColStarts[col + 1],
        };
        rest = PrByteView{rest.data + at + size, rest.size - at - size};
    }
    *nextTile = end + 1;
    return PrStatus_Ok;
}

} // namespace pr_impl
