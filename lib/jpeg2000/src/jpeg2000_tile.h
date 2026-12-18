// JPEG 2000's tiles: the partition of a tile's components into resolutions, subbands, precincts and code-blocks (T.800,
// Annex B), the packets that carry their code-blocks' data (B.9, B.10) in their progression (B.12), and the
// reconstruction of the tile's samples from them: dequantization (Annex E), the inverse wavelet transform (Annex F),
// the inverse component transform and the DC level shift (Annex G).

#pragma once

#include "pr/base.h"
#include "pr/jpeg2000.h"
#include "pr/raw_array.h"
#include "pr/status.h"

#include "jpeg2000/src/jpeg2000_block.h"
#include "jpeg2000/src/jpeg2000_codestream.h"
#include "jpeg2000/src/jpeg2000_wavelet.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A node of a tag tree (T.800, B.10.2): its parent, its value once known, and the least that it may be.
struct Jpeg2000TagNode {
    uint32_t parent;
    int32_t value;
    int32_t low;
};

// A code-block: its extent in its subband, its data's chunks and codeword segments, as lists through the tile's, and
// what the packet headers have said of it.
struct Jpeg2000Block {
    uint32_t x0;
    uint32_t y0;
    uint32_t x1;
    uint32_t y1;
    uint32_t firstChunk;
    uint32_t lastChunk;
    uint32_t firstSegment;
    uint32_t lastSegment;
    uint32_t segments;
    uint32_t passes;
    uint8_t lengthBits;         // Lblock (T.800, B.10.7.1)
    uint8_t zeroPlanes;
    bool included;
};

// A run of a code-block's data in the tile's packets, and the next of the code-block's.
struct Jpeg2000Chunk {
    const uint8_t* data;
    uint32_t size;
    uint32_t next;
};

// A codeword segment of a code-block, with the most passes that it may hold, and the next of the code-block's.
struct Jpeg2000BlockSegment {
    uint32_t bytes;
    uint32_t passes;
    uint32_t most;
    uint32_t next;
};

// A precinct's code-blocks of one subband, `wide` by `high` of the tile's from `firstBlock`, and their tag trees of
// inclusion and of zero bit planes, from the tile's nodes `inclusion` and `zeroPlanes`.
struct Jpeg2000PrecinctBand {
    uint32_t firstBlock;
    uint32_t wide;
    uint32_t high;
    uint32_t inclusion;
    uint32_t zeroPlanes;
};

// A precinct: its subbands' code-blocks, and the next layer of its packets.
struct Jpeg2000Precinct {
    Jpeg2000PrecinctBand bands[3];
    uint32_t nextLayer;
};

// A subband: its kind, its extent, where it lies in its tile-component's samples as they decode, the bit planes of its
// magnitudes, Mb (T.800, E.1), and its quantization step size, Δb, halved for the coefficients of code-blocks.
struct Jpeg2000TileBand {
    Jpeg2000Band kind;
    uint32_t x0;
    uint32_t y0;
    uint32_t x1;
    uint32_t y1;
    uint32_t offsetX;
    uint32_t offsetY;
    int32_t planes;
    float step;
};

// A resolution of a tile-component: its extent, its subbands, its precincts' and code-blocks' sizes as exponents, and
// its precincts, from the tile's `firstPrecinct`.
struct Jpeg2000Resolution {
    uint32_t x0;
    uint32_t y0;
    uint32_t x1;
    uint32_t y1;
    uint32_t bandCount;
    Jpeg2000TileBand bands[3];
    uint8_t precinctWidth;
    uint8_t precinctHeight;
    uint8_t blockWidth;
    uint8_t blockHeight;
    uint32_t precinctsWide;
    uint32_t precinctsHigh;
    uint32_t firstPrecinct;
};

// A tile-component: its coding, its extent, and its resolutions, from the tile's `firstResolution`.
struct Jpeg2000TileComponent {
    const Jpeg2000ComponentCoding* coding;
    uint32_t roiShift;
    uint32_t x0;
    uint32_t y0;
    uint32_t x1;
    uint32_t y1;
    uint32_t firstResolution;
};

// A code-block's contribution to a packet: the segment that it adds to, and its bytes.
struct Jpeg2000Contribution {
    uint32_t block;
    uint32_t segment;
    uint32_t bytes;
};

// A tile-component's samples, as a tile decodes them: `width` by `height` from (`x`, `y`) of the component's grid at
// the reduction, each row after the one before. A tile decodes the irreversible wavelet's coefficients in `real`.
struct Jpeg2000TilePlane {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
    RawArray<int32_t> samples;
    RawArray<float> real;
};

// A tile as it decodes, and the state of decoding, which a decoder keeps from one tile to the next.
struct Jpeg2000TileScratch {
    uint32_t x0;                    // the tile's extent on the reference grid
    uint32_t y0;
    uint32_t x1;
    uint32_t y1;
    RawArray<Jpeg2000TileComponent> components;
    RawArray<Jpeg2000Resolution> resolutions;
    RawArray<Jpeg2000Precinct> precincts;
    RawArray<Jpeg2000Block> blocks;
    RawArray<Jpeg2000TagNode> nodes;
    RawArray<Jpeg2000Chunk> chunks;
    RawArray<Jpeg2000BlockSegment> segments;
    RawArray<Jpeg2000Contribution> contributions;
    RawArray<uint8_t> joined;       // the tile-parts' data, if more than one
    RawArray<uint8_t> blockData;
    RawArray<Jpeg2000Segment> blockSegments;
    RawArray<int32_t> coefficients;
    Jpeg2000BlockScratch block;
    Jpeg2000WaveletScratch wavelet;
    RawArray<Jpeg2000TilePlane> planes;  // by component
};

// Frees what the scratch holds.
void jpeg2000TileScratchReset(Jpeg2000TileScratch& scratch);

// Returns the extent on the reference grid of tile `index`: its far edges in `x1` and `y1`.
void jpeg2000TileExtent(const Jpeg2000Codestream& codestream, uint32_t index, uint32_t* x0, uint32_t* y0, uint32_t* x1,
    uint32_t* y1);

// Decodes the tile at `index` at `reduction`, which none of its components' levels may be less than, into the planes of
// `scratch`, and adds the code-blocks' work to `*work`. Returns Truncated for a tile whose data ends early or that has
// none, InvalidData for packets that break the format, and Limit past `limits`: the planes hold what decoded.
PrStatus jpeg2000TileDecode(const Jpeg2000Codestream& codestream, uint32_t index, uint32_t reduction,
    const PrJpeg2000Limits& limits, uint64_t* work, Jpeg2000TileScratch& scratch);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
