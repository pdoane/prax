// JPEG 2000's codestream (T.800, Annex A): its main header, its tiles' headers and the bytes of their tile-parts, and
// the coding parameters that hold for each tile-component.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/jpeg2000.h"
#include "pr/raw_array.h"
#include "pr/status.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The most decomposition levels of a tile-component (T.800, Table A.15), and so the most resolutions and subbands.
constexpr uint32_t kJpeg2000MaxLevels = 32;
constexpr uint32_t kJpeg2000MaxResolutions = kJpeg2000MaxLevels + 1;
constexpr uint32_t kJpeg2000MaxBands = 3 * kJpeg2000MaxLevels + 1;

// The progression orders (T.800, Table A.16).
enum {
    Jpeg2000Progression_Lrcp,
    Jpeg2000Progression_Rlcp,
    Jpeg2000Progression_Rpcl,
    Jpeg2000Progression_Pcrl,
    Jpeg2000Progression_Cprl,
};
typedef uint8_t Jpeg2000Progression;

// The code-block styles (T.800, Table A.19).
enum {
    Jpeg2000BlockStyle_Bypass = 1 << 0,          // selective arithmetic coding bypass
    Jpeg2000BlockStyle_Reset = 1 << 1,           // reset of the contexts at each coding pass
    Jpeg2000BlockStyle_TerminateAll = 1 << 2,    // termination at each coding pass
    Jpeg2000BlockStyle_Causal = 1 << 3,          // vertically causal contexts
    Jpeg2000BlockStyle_Predictable = 1 << 4,     // predictable termination
    Jpeg2000BlockStyle_Segmentation = 1 << 5,    // segmentation symbols
};
typedef uint8_t Jpeg2000BlockStyle;

// The quantization styles (T.800, Table A.28).
enum {
    Jpeg2000Quantization_None,
    Jpeg2000Quantization_Derived,
    Jpeg2000Quantization_Expounded,
};
typedef uint8_t Jpeg2000Quantization;

// How a tile-component is coded (COD's SPcod and COC's SPcoc, T.800, A.6.1 and A.6.2).
struct Jpeg2000ComponentCoding {
    uint8_t levels;
    uint8_t blockWidth;             // the exponent of the code-blocks' width, which is 2 to 10
    uint8_t blockHeight;
    Jpeg2000BlockStyle blockStyle;
    bool reversible;                                // the 5/3 wavelet, or else the 9/7
    uint8_t precinctWidth[kJpeg2000MaxResolutions]; // by resolution, the exponent of the precincts' width
    uint8_t precinctHeight[kJpeg2000MaxResolutions];
};

// How a tile-component's coefficients are quantized (QCD's and QCC's fields, T.800, A.6.4 and A.6.5): by subband, in
// the order of the codestream, the exponent and mantissa of the step size.
struct Jpeg2000ComponentQuantization {
    Jpeg2000Quantization style;
    uint8_t guardBits;
    uint8_t exponent[kJpeg2000MaxBands];
    uint16_t mantissa[kJpeg2000MaxBands];
};

// A change of progression (POC, T.800, A.6.6): the packets of the layers below `layerEnd`, the resolutions from
// `resolutionStart` and below `resolutionEnd`, and the components from `componentStart` and below `componentEnd`, in
// `progression`.
struct Jpeg2000ProgressionChange {
    uint32_t resolutionStart;
    uint32_t componentStart;
    uint32_t layerEnd;
    uint32_t resolutionEnd;
    uint32_t componentEnd;
    Jpeg2000Progression progression;
};

// The parameters of a header, the main header's or a tile's, as it gives them: those of COD, by component those of COC
// and QCC, and of QCD, and the regions of interest. A tile's parameters take a tile-part header's over the main
// header's, a component's over the whole tile's (T.800, A.6).
struct Jpeg2000HeaderParams {
    Jpeg2000ComponentCoding coding;                          // the coding of COD
    RawArray<Jpeg2000ComponentCoding> componentCoding;       // the coding of COC, by component
    RawArray<bool> hasComponentCoding;
    Jpeg2000ComponentQuantization quantization;              // the quantization of QCD
    RawArray<Jpeg2000ComponentQuantization> componentQuantization;
    RawArray<bool> hasComponentQuantization;
    RawArray<uint8_t> roiShift;                         // the shift of RGN, by component
    RawArray<bool> hasRoiShift;
    RawArray<Jpeg2000ProgressionChange> changes;             // the progression changes of POC
    Jpeg2000Progression progression;
    uint16_t layers;
    bool componentTransform;
    bool startOfPacket;                                 // packets may begin with SOP markers
    bool endOfPacketHeader;                             // packet headers end with EPH markers
    bool hasCoding;
    bool hasQuantization;
};

// A PPM or PPT marker segment's data, and its index among the others, Zppm or Zppt.
struct Jpeg2000PackedSegment {
    uint32_t order;
    PrByteView bytes;
};

// A tile: its index, its header's parameters, the bytes of its tile-parts' data in order, and the packet headers that
// PPT or PPM markers move out of them, run together in order.
struct Jpeg2000Tile {
    uint32_t index;
    Jpeg2000HeaderParams params;
    RawArray<PrByteView> parts;
    RawArray<Jpeg2000PackedSegment> pptSegments;
    RawArray<uint8_t> packed;
    bool hasPacked;                 // the packet headers are in `packed`, not before each packet's data
    bool seen;                      // a tile-part of the tile is in the codestream
};

// A codestream: the image and tile sizes (SIZ, T.800, A.5.1), the main header's parameters, and the tiles.
struct Jpeg2000Codestream {
    uint32_t width;                 // Xsiz and Ysiz, the far edge of the image area on the reference grid
    uint32_t height;
    uint32_t imageX;                // XOsiz and YOsiz, where the image area begins
    uint32_t imageY;
    uint32_t tileWidth;
    uint32_t tileHeight;
    uint32_t tileX;                 // XTOsiz and YTOsiz, where the first tile begins
    uint32_t tileY;
    uint32_t tilesWide;
    uint32_t tilesHigh;
    RawArray<PrJpeg2000Component> components;
    Jpeg2000HeaderParams main;
    RawArray<Jpeg2000Tile> tiles;        // by tile index
    RawArray<Jpeg2000PackedSegment> ppmSegments;
    RawArray<uint8_t> ppm;              // PPM's data, run together in order
    RawArray<PrByteView> packedMain;    // PPM's packet headers, for each tile-part in the codestream's order
    bool truncated;                     // the codestream ends within a tile-part
};

// Frees what a header's parameters hold.
void jpeg2000HeaderParamsReset(Jpeg2000HeaderParams& params);

// Frees what the codestream holds.
void jpeg2000CodestreamReset(Jpeg2000Codestream& codestream);

// Reads the codestream in `bytes` into `*out`. Returns InvalidData for markers that break the format, Truncated for a
// main header that ends early, and NotSupported for a codestream of T.801's extensions. A codestream whose tile-parts
// end early reads as far as they go, and sets `truncated`.
PrStatus jpeg2000CodestreamRead(PrByteView bytes, const PrJpeg2000Limits& limits, Jpeg2000Codestream* out);

// Returns the coding of component `component` of `tile`.
const Jpeg2000ComponentCoding& jpeg2000TileCoding(const Jpeg2000Codestream& codestream, const Jpeg2000Tile& tile,
    uint32_t component);

// Returns the quantization of component `component` of `tile`.
const Jpeg2000ComponentQuantization& jpeg2000TileQuantization(const Jpeg2000Codestream& codestream, const Jpeg2000Tile& tile,
    uint32_t component);

// Returns the region of interest's shift of component `component` of `tile`.
uint32_t jpeg2000TileRoiShift(const Jpeg2000Codestream& codestream, const Jpeg2000Tile& tile, uint32_t component);

// Returns the parameters of COD's SGcod that hold for `tile`: its own header's, or else the main header's.
const Jpeg2000HeaderParams& jpeg2000TileGlobal(const Jpeg2000Codestream& codestream, const Jpeg2000Tile& tile);

// Returns the progression changes that hold for `tile`: its own, or else the main header's.
const RawArray<Jpeg2000ProgressionChange>& jpeg2000TileChanges(const Jpeg2000Codestream& codestream, const Jpeg2000Tile& tile);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
