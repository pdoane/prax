// JPEG 2000's tiles: their structure, their packets, and the reconstruction of their samples.

#include "jpeg2000/src/jpeg2000_tile.h"

#include "pr/float.h"
#include "pr/mem.h"

namespace pr_impl {

namespace {

constexpr uint32_t kNone = 0xFFFFFFFF;

// The most code-blocks' contributions to a packet are those of a precinct's code-blocks' segments: the most a precinct
// holds is bounded by the data, so this bounds only what a broken header claims.
constexpr uint32_t kMostLengthBits = 32;

uint32_t ceilShift(uint64_t value, uint32_t shift) {
    return uint32_t((value + (uint64_t(1) << shift) - 1) >> shift);
}

uint32_t ceilDivide(uint64_t value, uint64_t divisor) {
    return uint32_t((value + divisor - 1) / divisor);
}

uint32_t floorLog2(uint32_t value) {
    uint32_t log = 0;
    while (value > 1) {
        value >>= 1;
        ++log;
    }
    return log;
}

// Grows `array` by `count`, within the bytes that `limits` allow a tile. Returns the index of the first new element, or
// kNone past the limits.
template <typename T>
uint32_t grow(RawArray<T>& array, uint64_t count, uint64_t* bytes, const PrJpeg2000Limits& limits) {
    *bytes += count * sizeof(T);
    if (*bytes > limits.workingBytes || array.count + count > 0x7FFFFFFF)
        return kNone;
    const uint32_t first = array.count;
    array.resize(uint32_t(first + count));
    prMemZero(array.data + first, size_t(count) * sizeof(T));
    return first;
}

// Adds a tag tree of `wide` by `high` leaves to `nodes`. Returns the index of its first leaf, or kNone past the limits.
uint32_t addTagTree(RawArray<Jpeg2000TagNode>& nodes, uint32_t wide, uint32_t high, uint64_t* bytes,
        const PrJpeg2000Limits& limits) {
    uint64_t count = 0;
    for (uint32_t w = wide, h = high;; w = (w + 1) / 2, h = (h + 1) / 2) {
        count += uint64_t(w) * h;
        if (w <= 1 && h <= 1)
            break;
    }
    const uint32_t first = grow(nodes, count, bytes, limits);
    if (first == kNone)
        return kNone;
    uint32_t level = first;
    for (uint32_t w = wide, h = high;; w = (w + 1) / 2, h = (h + 1) / 2) {
        const uint32_t up = level + w * h;
        const uint32_t upWide = (w + 1) / 2;
        const bool root = w <= 1 && h <= 1;
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                Jpeg2000TagNode& node = nodes.data[level + y * w + x];
                node.parent = root ? kNone : up + (y / 2) * upWide + x / 2;
                node.value = 0x7FFFFFFF;
                node.low = 0;
            }
        }
        if (root)
            break;
        level = up;
    }
    return first;
}

// Reads the bits of a packet header (T.800, B.10.1): after a 0xFF byte, a zero bit is stuffed.
struct HeaderBits {
    const uint8_t* data;
    size_t size;
    size_t at;
    uint32_t buffer;
    uint32_t count;
    bool overrun;

    uint32_t bit() {
        if (count == 0) {
            buffer = (buffer << 8) & 0xFFFF;
            count = buffer == 0xFF00 ? 7 : 8;
            if (at < size) {
                buffer |= data[at];
            } else {
                overrun = true;
            }
            ++at;
        }
        --count;
        return (buffer >> count) & 1;
    }

    uint32_t bits(uint32_t n) {
        uint32_t value = 0;
        for (uint32_t i = 0; i < n; ++i)
            value = (value << 1) | bit();
        return value;
    }

    // Ends the header at a byte, past the byte that a stuffed bit after a final 0xFF needs.
    void align() {
        count = 0;
        if ((buffer & 0xFF) == 0xFF) {
            buffer = 0;
            ++at;
        }
    }
};

// Decodes whether the value of leaf `leaf` of a tag tree is less than `threshold` (T.800, B.10.2).
bool tagDecode(HeaderBits& bits, Jpeg2000TagNode* nodes, uint32_t leaf, int32_t threshold) {
    uint32_t path[34];
    uint32_t depth = 0;
    for (uint32_t node = leaf; node != kNone && depth < 34; node = nodes[node].parent)
        path[depth++] = node;
    int32_t low = 0;
    Jpeg2000TagNode* node = nullptr;
    while (depth != 0) {
        node = &nodes[path[--depth]];
        if (low > node->low)
            node->low = low;
        else
            low = node->low;
        while (low < threshold && low < node->value) {
            if (bits.bit() != 0) {
                node->value = low;
                break;
            }
            ++low;
        }
        node->low = low;
        if (bits.overrun)
            return false;
    }
    return node != nullptr && node->value < threshold;
}

// Reads the number of coding passes that a code-block adds (T.800, Table B.4).
uint32_t readPasses(HeaderBits& bits) {
    if (bits.bit() == 0)
        return 1;
    if (bits.bit() == 0)
        return 2;
    uint32_t n = bits.bits(2);
    if (n != 3)
        return 3 + n;
    n = bits.bits(5);
    if (n != 31)
        return 6 + n;
    return 37 + bits.bits(7);
}

// Returns the most passes of a code-block's segment `index`, by its style (T.800, D.4 and Table D.9).
uint32_t segmentPasses(Jpeg2000BlockStyle style, uint32_t index) {
    if ((style & Jpeg2000BlockStyle_TerminateAll) != 0)
        return 1;
    if ((style & Jpeg2000BlockStyle_Bypass) != 0)
        return index == 0 ? 10 : (index & 1) != 0 ? 2 : 1;
    return kJpeg2000MaxPasses;
}

// The gain of a subband's nominal dynamic range (T.800, Table E.1), as a power of two.
uint32_t bandGain(Jpeg2000Band kind) {
    return kind == Jpeg2000Band_Ll ? 0 : kind == Jpeg2000Band_Hh ? 2 : 1;
}

// Builds the tile's structure: its components, resolutions, subbands, precincts and code-blocks.
PrStatus build(const Jpeg2000Codestream& codestream, const Jpeg2000Tile& tile, const PrJpeg2000Limits& limits,
        Jpeg2000TileScratch& scratch) {
    uint64_t bytes = 0;
    for (uint32_t c = 0; c < codestream.components.count; ++c) {
        const PrJpeg2000Component& component = codestream.components.data[c];
        const Jpeg2000ComponentCoding& coding = jpeg2000TileCoding(codestream, tile, c);
        const Jpeg2000ComponentQuantization& quantization = jpeg2000TileQuantization(codestream, tile, c);
        Jpeg2000TileComponent& tc = scratch.components.data[c];
        tc.coding = &coding;
        tc.roiShift = jpeg2000TileRoiShift(codestream, tile, c);
        tc.x0 = ceilDivide(scratch.x0, component.subsampling.x);
        tc.y0 = ceilDivide(scratch.y0, component.subsampling.y);
        tc.x1 = ceilDivide(scratch.x1, component.subsampling.x);
        tc.y1 = ceilDivide(scratch.y1, component.subsampling.y);
        const uint32_t levels = coding.levels;
        tc.firstResolution = grow(scratch.resolutions, levels + 1, &bytes, limits);
        if (tc.firstResolution == kNone)
            return PrStatus_Limit;
        for (uint32_t r = 0; r <= levels; ++r) {
            Jpeg2000Resolution& res = scratch.resolutions.data[tc.firstResolution + r];
            const uint32_t n = levels - r;
            res.x0 = ceilShift(tc.x0, n);
            res.y0 = ceilShift(tc.y0, n);
            res.x1 = ceilShift(tc.x1, n);
            res.y1 = ceilShift(tc.y1, n);
            res.precinctWidth = coding.precinctWidth[r];
            res.precinctHeight = coding.precinctHeight[r];
            const uint32_t below = r > 0 ? 1 : 0;
            const uint32_t widest = res.precinctWidth - below;
            const uint32_t highest = res.precinctHeight - below;
            res.blockWidth = uint8_t(coding.blockWidth < widest ? coding.blockWidth : widest);
            res.blockHeight = uint8_t(coding.blockHeight < highest ? coding.blockHeight : highest);
            res.precinctsWide = res.x1 > res.x0 ? ceilShift(res.x1, res.precinctWidth) - (res.x0 >> res.precinctWidth) : 0;
            res.precinctsHigh = res.y1 > res.y0 ? ceilShift(res.y1, res.precinctHeight) - (res.y0 >> res.precinctHeight) : 0;
            if (res.precinctsHigh == 0)
                res.precinctsWide = 0;
            res.bandCount = r == 0 ? 1 : 3;
            const Jpeg2000Resolution* lower = r > 0 ? &scratch.resolutions.data[tc.firstResolution + r - 1] : nullptr;
            for (uint32_t b = 0; b < res.bandCount; ++b) {
                Jpeg2000TileBand& band = res.bands[b];
                band.kind = Jpeg2000Band(r == 0 ? Jpeg2000Band_Ll : b + 1);
                const uint32_t level = r == 0 ? levels : n + 1;
                const uint32_t index = r == 0 ? 0 : 3 * (r - 1) + b + 1;
                if (r == 0) {
                    band.x0 = res.x0;
                    band.y0 = res.y0;
                    band.x1 = res.x1;
                    band.y1 = res.y1;
                } else {
                    const int64_t half = int64_t(1) << (level - 1);
                    const int64_t ox = (band.kind & 1) != 0 ? half : 0;
                    const int64_t oy = (band.kind & 2) != 0 ? half : 0;
                    const int64_t rounding = (int64_t(1) << level) - 1;
                    band.x0 = uint32_t((int64_t(tc.x0) - ox + rounding) >> level);
                    band.y0 = uint32_t((int64_t(tc.y0) - oy + rounding) >> level);
                    band.x1 = uint32_t((int64_t(tc.x1) - ox + rounding) >> level);
                    band.y1 = uint32_t((int64_t(tc.y1) - oy + rounding) >> level);
                    band.offsetX = (band.kind & 1) != 0 ? lower->x1 - lower->x0 : 0;
                    band.offsetY = (band.kind & 2) != 0 ? lower->y1 - lower->y0 : 0;
                }
                // The exponent and mantissa of the subband's step size (T.800, E.1.1).
                uint32_t exponent;
                uint32_t mantissa;
                if (quantization.style == Jpeg2000Quantization_Derived) {
                    const int32_t derived = int32_t(quantization.exponent[0]) - int32_t(levels) + int32_t(level);
                    exponent = derived < 0 ? 0 : uint32_t(derived);
                    mantissa = quantization.mantissa[0];
                } else {
                    exponent = quantization.exponent[index < kJpeg2000MaxBands ? index : kJpeg2000MaxBands - 1];
                    mantissa = quantization.mantissa[index < kJpeg2000MaxBands ? index : kJpeg2000MaxBands - 1];
                }
                band.planes = int32_t(quantization.guardBits) + int32_t(exponent) - 1;
                const int32_t range = int32_t(component.precision) + int32_t(bandGain(band.kind));
                band.step = float((1.0 + mantissa / 2048.0) * prF64Exp2(range - int32_t(exponent)) * 0.5);
            }
            res.firstPrecinct = grow(scratch.precincts, uint64_t(res.precinctsWide) * res.precinctsHigh, &bytes, limits);
            if (res.firstPrecinct == kNone)
                return PrStatus_Limit;
            for (uint32_t py = 0; py < res.precinctsHigh; ++py) {
                for (uint32_t px = 0; px < res.precinctsWide; ++px) {
                    Jpeg2000Precinct& precinct = scratch.precincts.data[res.firstPrecinct + py * res.precinctsWide + px];
                    // The precinct's extent in its subbands, whose partition is half the resolution's above the lowest.
                    const uint32_t shiftX = res.precinctWidth - below;
                    const uint32_t shiftY = res.precinctHeight - below;
                    const uint64_t startX = uint64_t((res.x0 >> res.precinctWidth) + px) << shiftX;
                    const uint64_t startY = uint64_t((res.y0 >> res.precinctHeight) + py) << shiftY;
                    for (uint32_t b = 0; b < res.bandCount; ++b) {
                        const Jpeg2000TileBand& band = res.bands[b];
                        Jpeg2000PrecinctBand& pb = precinct.bands[b];
                        const uint64_t x0 = startX > band.x0 ? startX : band.x0;
                        const uint64_t y0 = startY > band.y0 ? startY : band.y0;
                        const uint64_t endX = startX + (uint64_t(1) << shiftX);
                        const uint64_t endY = startY + (uint64_t(1) << shiftY);
                        const uint64_t x1 = endX < band.x1 ? endX : band.x1;
                        const uint64_t y1 = endY < band.y1 ? endY : band.y1;
                        if (x0 >= x1 || y0 >= y1)
                            continue;
                        const uint32_t bx0 = uint32_t(x0 >> res.blockWidth);
                        const uint32_t by0 = uint32_t(y0 >> res.blockHeight);
                        pb.wide = ceilShift(x1, res.blockWidth) - bx0;
                        pb.high = ceilShift(y1, res.blockHeight) - by0;
                        pb.firstBlock = grow(scratch.blocks, uint64_t(pb.wide) * pb.high, &bytes, limits);
                        if (pb.firstBlock == kNone)
                            return PrStatus_Limit;
                        pb.inclusion = addTagTree(scratch.nodes, pb.wide, pb.high, &bytes, limits);
                        pb.zeroPlanes = addTagTree(scratch.nodes, pb.wide, pb.high, &bytes, limits);
                        if (pb.inclusion == kNone || pb.zeroPlanes == kNone)
                            return PrStatus_Limit;
                        for (uint32_t y = 0; y < pb.high; ++y) {
                            for (uint32_t x = 0; x < pb.wide; ++x) {
                                Jpeg2000Block& block = scratch.blocks.data[pb.firstBlock + y * pb.wide + x];
                                const uint64_t cx0 = uint64_t(bx0 + x) << res.blockWidth;
                                const uint64_t cy0 = uint64_t(by0 + y) << res.blockHeight;
                                const uint64_t cx1 = cx0 + (uint64_t(1) << res.blockWidth);
                                const uint64_t cy1 = cy0 + (uint64_t(1) << res.blockHeight);
                                block.x0 = uint32_t(cx0 > x0 ? cx0 : x0);
                                block.y0 = uint32_t(cy0 > y0 ? cy0 : y0);
                                block.x1 = uint32_t(cx1 < x1 ? cx1 : x1);
                                block.y1 = uint32_t(cy1 < y1 ? cy1 : y1);
                                block.firstChunk = kNone;
                                block.lastChunk = kNone;
                                block.firstSegment = kNone;
                                block.lastSegment = kNone;
                            }
                        }
                    }
                }
            }
        }
    }
    return PrStatus_Ok;
}

// The streams of a tile's packets: their data, and the headers, which PPM or PPT may move out of it.
struct Streams {
    const uint8_t* data;
    size_t size;
    size_t at;
    const uint8_t* headers;
    size_t headersSize;
    size_t headersAt;
    bool packed;
    bool startOfPacket;
    bool endOfPacketHeader;
    bool truncated;
};

// Reads the packet of `layer` of `precinct`, of resolution `res` of tile-component `tc`. Returns Truncated at the end
// of the data, and InvalidData for a header that breaks the format.
PrStatus readPacket(Jpeg2000TileScratch& scratch, Streams& streams, const Jpeg2000TileComponent& tc,
        const Jpeg2000Resolution& res, Jpeg2000Precinct& precinct, uint32_t layer) {
    // A packet may begin with an SOP marker segment (T.800, A.8.1), in the data.
    if (streams.startOfPacket && streams.size - streams.at >= 6 && streams.data[streams.at] == 0xFF &&
            streams.data[streams.at + 1] == 0x91)
        streams.at += 6;
    const uint8_t* headers = streams.packed ? streams.headers : streams.data;
    const size_t headersSize = streams.packed ? streams.headersSize : streams.size;
    size_t& headersAt = streams.packed ? streams.headersAt : streams.at;
    if (headersAt >= headersSize)
        return PrStatus_Truncated;
    HeaderBits bits{headers, headersSize, headersAt, 0, 0, false};
    scratch.contributions.clear();
    const Jpeg2000BlockStyle style = tc.coding->blockStyle;
    if (bits.bit() != 0) {
        for (uint32_t b = 0; b < res.bandCount; ++b) {
            const Jpeg2000PrecinctBand& pb = precinct.bands[b];
            const uint32_t count = pb.wide * pb.high;
            for (uint32_t i = 0; i < count; ++i) {
                const uint32_t index = pb.firstBlock + i;
                Jpeg2000Block& block = scratch.blocks.data[index];
                bool included;
                if (block.included)
                    included = bits.bit() != 0;
                else
                    included = tagDecode(bits, scratch.nodes.data, pb.inclusion + i, int32_t(layer) + 1);
                if (bits.overrun)
                    return PrStatus_Truncated;
                if (!included)
                    continue;
                if (!block.included) {
                    int32_t threshold = 1;
                    while (!tagDecode(bits, scratch.nodes.data, pb.zeroPlanes + i, threshold)) {
                        if (bits.overrun)
                            return PrStatus_Truncated;
                        if (++threshold > 64)
                            return PrStatus_InvalidData;
                    }
                    block.included = true;
                    block.zeroPlanes = uint8_t(threshold - 1);
                    block.lengthBits = 3;
                }
                uint32_t passes = readPasses(bits);
                while (bits.bit() != 0) {
                    if (++block.lengthBits > kMostLengthBits || bits.overrun)
                        return bits.overrun ? PrStatus_Truncated : PrStatus_InvalidData;
                }
                if (block.passes + passes > kJpeg2000MaxPasses)
                    return PrStatus_InvalidData;
                block.passes += passes;
                // The passes fill the code-block's last segment, then new ones, each of whose bytes the header gives.
                while (passes != 0) {
                    uint32_t at = block.lastSegment;
                    if (at == kNone || scratch.segments.data[at].passes == scratch.segments.data[at].most) {
                        at = scratch.segments.count;
                        Jpeg2000BlockSegment segment{0, 0, segmentPasses(style, block.segments), kNone};
                        scratch.segments.push(segment);
                        if (block.lastSegment == kNone)
                            block.firstSegment = at;
                        else
                            scratch.segments.data[block.lastSegment].next = at;
                        block.lastSegment = at;
                        ++block.segments;
                    }
                    Jpeg2000BlockSegment& segment = scratch.segments.data[at];
                    const uint32_t room = segment.most - segment.passes;
                    const uint32_t taken = passes < room ? passes : room;
                    segment.passes += taken;
                    passes -= taken;
                    const uint32_t lengthBits = block.lengthBits + floorLog2(taken);
                    if (lengthBits > kMostLengthBits)
                        return PrStatus_InvalidData;
                    scratch.contributions.push(Jpeg2000Contribution{index, at, bits.bits(lengthBits)});
                }
                if (bits.overrun)
                    return PrStatus_Truncated;
            }
        }
    }
    bits.align();
    if (bits.overrun || bits.at > headersSize)
        return PrStatus_Truncated;
    headersAt = bits.at;
    // A packet header may end with an EPH marker (T.800, A.8.2).
    if (streams.endOfPacketHeader && headersSize - headersAt >= 2 && headers[headersAt] == 0xFF &&
            headers[headersAt + 1] == 0x92)
        headersAt += 2;
    for (const Jpeg2000Contribution& contribution : scratch.contributions) {
        const size_t left = streams.size - streams.at;
        const uint32_t size = contribution.bytes < left ? contribution.bytes : uint32_t(left);
        Jpeg2000Block& block = scratch.blocks.data[contribution.block];
        const uint32_t chunk = scratch.chunks.count;
        scratch.chunks.push(Jpeg2000Chunk{streams.data + streams.at, size, kNone});
        if (block.lastChunk == kNone)
            block.firstChunk = chunk;
        else
            scratch.chunks.data[block.lastChunk].next = chunk;
        block.lastChunk = chunk;
        scratch.segments.data[contribution.segment].bytes += size;
        streams.at += size;
        if (size < contribution.bytes)
            return PrStatus_Truncated;
    }
    return PrStatus_Ok;
}

// The position-driven progressions' walk of a tile: the step on the reference grid between the precincts of the
// components and resolutions of a progression, and whether a position begins a precinct (T.800, B.12.1.3).
struct Positions {
    const Jpeg2000Codestream& codestream;
    const Jpeg2000TileScratch& scratch;

    // Returns the index of the precinct of resolution `r` of component `c` that begins at (`x`, `y`), or kNone.
    uint32_t precinctAt(uint32_t c, uint32_t r, uint64_t x, uint64_t y) const {
        const Jpeg2000TileComponent& tc = scratch.components.data[c];
        const uint32_t levels = tc.coding->levels;
        if (r > levels)
            return kNone;
        const Jpeg2000Resolution& res = scratch.resolutions.data[tc.firstResolution + r];
        if (res.precinctsWide == 0)
            return kNone;
        const uint32_t level = levels - r;
        const uint64_t dx = codestream.components.data[c].subsampling.x;
        const uint64_t dy = codestream.components.data[c].subsampling.y;
        const uint32_t rpx = res.precinctWidth + level;
        const uint32_t rpy = res.precinctHeight + level;
        const bool alignedY = y % (dy << rpy) == 0 ||
            (y == scratch.y0 && ((uint64_t(res.y0) << level) & ((uint64_t(1) << rpy) - 1)) != 0);
        const bool alignedX = x % (dx << rpx) == 0 ||
            (x == scratch.x0 && ((uint64_t(res.x0) << level) & ((uint64_t(1) << rpx) - 1)) != 0);
        if (!alignedX || !alignedY)
            return kNone;
        const uint64_t px = (((x + (dx << level) - 1) / (dx << level)) >> res.precinctWidth) -
            (res.x0 >> res.precinctWidth);
        const uint64_t py = (((y + (dy << level) - 1) / (dy << level)) >> res.precinctHeight) -
            (res.y0 >> res.precinctHeight);
        if (px >= res.precinctsWide || py >= res.precinctsHigh)
            return kNone;
        return res.firstPrecinct + uint32_t(py) * res.precinctsWide + uint32_t(px);
    }

    // Returns the step of the positions of the components and resolutions in the ranges, horizontally if `vertical` is
    // false.
    uint64_t step(uint32_t c0, uint32_t c1, uint32_t r0, uint32_t r1, bool vertical) const {
        uint64_t least = ~uint64_t(0);
        for (uint32_t c = c0; c < c1; ++c) {
            const Jpeg2000TileComponent& tc = scratch.components.data[c];
            const uint32_t levels = tc.coding->levels;
            const PrUVec2 subsampling = codestream.components.data[c].subsampling;
            for (uint32_t r = r0; r < r1 && r <= levels; ++r) {
                const Jpeg2000Resolution& res = scratch.resolutions.data[tc.firstResolution + r];
                const uint32_t shift = (vertical ? res.precinctHeight : res.precinctWidth) + levels - r;
                const uint64_t value = uint64_t(vertical ? subsampling.y : subsampling.x) << shift;
                if (value < least)
                    least = value;
            }
        }
        return least;
    }
};

// Reads the tile's packets in their progressions, as far as its data goes.
PrStatus readPackets(const Jpeg2000Codestream& codestream, const Jpeg2000Tile& tile, Jpeg2000TileScratch& scratch,
        Streams& streams) {
    const Jpeg2000HeaderParams& global = jpeg2000TileGlobal(codestream, tile);
    const RawArray<Jpeg2000ProgressionChange>& changes = jpeg2000TileChanges(codestream, tile);
    const uint32_t componentCount = codestream.components.count;
    uint32_t mostResolutions = 0;
    for (uint32_t c = 0; c < componentCount; ++c) {
        const uint32_t resolutions = scratch.components.data[c].coding->levels + 1u;
        mostResolutions = resolutions > mostResolutions ? resolutions : mostResolutions;
    }
    Jpeg2000ProgressionChange whole{0, 0, global.layers, mostResolutions, componentCount, global.progression};
    const Jpeg2000ProgressionChange* list = changes.count != 0 ? changes.data : &whole;
    const uint32_t listCount = changes.count != 0 ? changes.count : 1;
    PrStatus status = PrStatus_Ok;
    // Reads the packet of `layer` of a precinct, once, in order of layers.
    const auto packet = [&](uint32_t c, uint32_t r, uint32_t p, uint32_t layer) {
        Jpeg2000Precinct& precinct = scratch.precincts.data[p];
        if (layer < precinct.nextLayer)
            return true;
        precinct.nextLayer = layer + 1;
        const Jpeg2000TileComponent& tc = scratch.components.data[c];
        status = readPacket(scratch, streams, tc, scratch.resolutions.data[tc.firstResolution + r], precinct, layer);
        return status == PrStatus_Ok;
    };
    const auto precincts = [&](uint32_t c, uint32_t r, uint32_t layer) {
        const Jpeg2000TileComponent& tc = scratch.components.data[c];
        if (r > tc.coding->levels)
            return true;
        const Jpeg2000Resolution& res = scratch.resolutions.data[tc.firstResolution + r];
        const uint32_t count = res.precinctsWide * res.precinctsHigh;
        for (uint32_t p = 0; p < count; ++p) {
            if (!packet(c, r, res.firstPrecinct + p, layer))
                return false;
        }
        return true;
    };
    const Positions positions{codestream, scratch};
    for (uint32_t i = 0; i < listCount; ++i) {
        const Jpeg2000ProgressionChange& change = list[i];
        const uint32_t layers = change.layerEnd < global.layers ? change.layerEnd : global.layers;
        const uint32_t r0 = change.resolutionStart;
        const uint32_t r1 = change.resolutionEnd < mostResolutions ? change.resolutionEnd : mostResolutions;
        const uint32_t c0 = change.componentStart;
        const uint32_t c1 = change.componentEnd < componentCount ? change.componentEnd : componentCount;
        // Visits the precincts that begin at (x, y) of the components and resolutions, all of their layers.
        const auto at = [&](uint32_t c, uint32_t r, uint64_t x, uint64_t y) {
            const uint32_t p = positions.precinctAt(c, r, x, y);
            if (p == kNone)
                return true;
            for (uint32_t l = 0; l < layers; ++l) {
                if (!packet(c, r, p, l))
                    return false;
            }
            return true;
        };
        // Visits the positions of the tile in raster order.
        const auto raster = [&](auto visit) {
            const uint64_t stepX = positions.step(c0, c1, r0, r1, false);
            const uint64_t stepY = positions.step(c0, c1, r0, r1, true);
            if (stepX == ~uint64_t(0) || stepY == ~uint64_t(0))
                return true;
            for (uint64_t y = scratch.y0; y < scratch.y1; y += stepY - y % stepY) {
                for (uint64_t x = scratch.x0; x < scratch.x1; x += stepX - x % stepX) {
                    if (!visit(x, y))
                        return false;
                }
            }
            return true;
        };
        bool going = true;
        switch (change.progression) {
            case Jpeg2000Progression_Lrcp:
                for (uint32_t l = 0; l < layers && going; ++l)
                    for (uint32_t r = r0; r < r1 && going; ++r)
                        for (uint32_t c = c0; c < c1 && going; ++c)
                            going = precincts(c, r, l);
                break;
            case Jpeg2000Progression_Rlcp:
                for (uint32_t r = r0; r < r1 && going; ++r)
                    for (uint32_t l = 0; l < layers && going; ++l)
                        for (uint32_t c = c0; c < c1 && going; ++c)
                            going = precincts(c, r, l);
                break;
            case Jpeg2000Progression_Rpcl:
                for (uint32_t r = r0; r < r1 && going; ++r) {
                    going = raster([&](uint64_t x, uint64_t y) {
                        for (uint32_t c = c0; c < c1; ++c) {
                            if (!at(c, r, x, y))
                                return false;
                        }
                        return true;
                    });
                }
                break;
            case Jpeg2000Progression_Pcrl:
                going = raster([&](uint64_t x, uint64_t y) {
                    for (uint32_t c = c0; c < c1; ++c) {
                        for (uint32_t r = r0; r < r1; ++r) {
                            if (!at(c, r, x, y))
                                return false;
                        }
                    }
                    return true;
                });
                break;
            default:
                for (uint32_t c = c0; c < c1 && going; ++c) {
                    going = raster([&](uint64_t x, uint64_t y) {
                        for (uint32_t r = r0; r < r1; ++r) {
                            if (!at(c, r, x, y))
                                return false;
                        }
                        return true;
                    });
                }
                break;
        }
        if (!going)
            break;
    }
    return status;
}

// Decodes the code-blocks of the resolutions up to `top` of tile-component `c` into its plane's coefficients.
PrStatus decodeBlocks(Jpeg2000TileScratch& scratch, uint32_t c, uint32_t top, const PrJpeg2000Limits& limits, uint64_t* work) {
    const Jpeg2000TileComponent& tc = scratch.components.data[c];
    Jpeg2000TilePlane& plane = scratch.planes.data[c];
    const bool reversible = tc.coding->reversible;
    PrStatus status = PrStatus_Ok;
    for (uint32_t r = 0; r <= top; ++r) {
        const Jpeg2000Resolution& res = scratch.resolutions.data[tc.firstResolution + r];
        const uint32_t precinctCount = res.precinctsWide * res.precinctsHigh;
        for (uint32_t p = 0; p < precinctCount; ++p) {
            const Jpeg2000Precinct& precinct = scratch.precincts.data[res.firstPrecinct + p];
            for (uint32_t b = 0; b < res.bandCount; ++b) {
                const Jpeg2000TileBand& band = res.bands[b];
                const Jpeg2000PrecinctBand& pb = precinct.bands[b];
                for (uint32_t i = 0; i < pb.wide * pb.high; ++i) {
                    const Jpeg2000Block& block = scratch.blocks.data[pb.firstBlock + i];
                    if (block.firstSegment == kNone)
                        continue;
                    const uint32_t width = block.x1 - block.x0;
                    const uint32_t height = block.y1 - block.y0;
                    // The zero bit planes count down from the most that the shift of a region of interest adds to.
                    const int32_t planes = band.planes + int32_t(tc.roiShift) - int32_t(block.zeroPlanes);
                    if (planes <= 0)
                        continue;
                    *work += uint64_t(width) * height * uint32_t(planes);
                    if (*work > limits.work)
                        return PrStatus_Limit;
                    scratch.blockData.clear();
                    for (uint32_t k = block.firstChunk; k != kNone; k = scratch.chunks.data[k].next)
                        scratch.blockData.append(scratch.chunks.data[k].data, scratch.chunks.data[k].size);
                    scratch.blockSegments.clear();
                    for (uint32_t k = block.firstSegment; k != kNone; k = scratch.segments.data[k].next)
                        scratch.blockSegments.push(Jpeg2000Segment{
                            scratch.segments.data[k].bytes,
                            scratch.segments.data[k].passes,
                        });
                    scratch.coefficients.resize(width * height);
                    const Jpeg2000BlockParams params{
                        .width = width,
                        .height = height,
                        .style = tc.coding->blockStyle,
                        .band = band.kind,
                        .planes = uint32_t(planes),
                        .roiShift = tc.roiShift,
                    };
                    const PrStatus decoded = jpeg2000BlockDecode(scratch.block, params, scratch.blockData.data,
                        scratch.blockSegments.data, scratch.blockSegments.count, scratch.coefficients.data);
                    if (decoded != PrStatus_Ok) {
                        status = decoded;
                        continue;
                    }
                    // Dequantization (T.800, E.1): halving the coefficients, or scaling them by the step size.
                    const uint32_t x = band.offsetX + block.x0 - band.x0;
                    const uint32_t y = band.offsetY + block.y0 - band.y0;
                    const int32_t* from = scratch.coefficients.data;
                    for (uint32_t row = 0; row < height; ++row) {
                        const size_t at = size_t(y + row) * plane.width + x;
                        if (reversible) {
                            int32_t* to = plane.samples.data + at;
                            for (uint32_t col = 0; col < width; ++col)
                                to[col] = from[col] / 2;
                        } else {
                            float* to = plane.real.data + at;
                            for (uint32_t col = 0; col < width; ++col)
                                to[col] = float(from[col]) * band.step;
                        }
                        from += width;
                    }
                }
            }
        }
    }
    return status;
}

// Makes the samples of resolution `top` of tile-component `c` from its subbands' coefficients.
void inverseTransform(Jpeg2000TileScratch& scratch, uint32_t c, uint32_t top) {
    const Jpeg2000TileComponent& tc = scratch.components.data[c];
    Jpeg2000TilePlane& plane = scratch.planes.data[c];
    for (uint32_t r = 1; r <= top; ++r) {
        const Jpeg2000Resolution& res = scratch.resolutions.data[tc.firstResolution + r];
        const Jpeg2000Resolution& lower = scratch.resolutions.data[tc.firstResolution + r - 1];
        const Jpeg2000WaveletLevel level{
            .x = res.x0,
            .y = res.y0,
            .width = res.x1 - res.x0,
            .height = res.y1 - res.y0,
            .lowWidth = lower.x1 - lower.x0,
            .lowHeight = lower.y1 - lower.y0,
            .stride = plane.width,
        };
        if (tc.coding->reversible)
            jpeg2000WaveletReversible(scratch.wavelet, level, plane.samples.data);
        else
            jpeg2000WaveletIrreversible(scratch.wavelet, level, plane.real.data);
    }
}

// Rounds a plane's real samples to its integers.
void roundPlane(Jpeg2000TilePlane& plane) {
    constexpr float kLargest = 2147483520.0f;   // the largest float below 2^31
    const size_t count = size_t(plane.width) * plane.height;
    for (size_t i = 0; i < count; ++i) {
        float value = plane.real.data[i];
        value = value > kLargest ? kLargest : value < -kLargest ? -kLargest : value;
        plane.samples.data[i] = int32_t(prF32RoundEven(value));
    }
}

// Converts the first three planes from their component transform (T.800, G.2 and G.3).
void inverseComponentTransform(Jpeg2000TileScratch& scratch, bool reversible) {
    Jpeg2000TilePlane* planes = scratch.planes.data;
    const size_t count = size_t(planes[0].width) * planes[0].height;
    if (reversible) {
        int32_t* y0 = planes[0].samples.data;
        int32_t* y1 = planes[1].samples.data;
        int32_t* y2 = planes[2].samples.data;
        for (size_t i = 0; i < count; ++i) {
            const int32_t g = y0[i] - ((y2[i] + y1[i]) >> 2);
            const int32_t r = y2[i] + g;
            const int32_t b = y1[i] + g;
            y0[i] = r;
            y1[i] = g;
            y2[i] = b;
        }
        return;
    }
    float* y0 = planes[0].real.data;
    float* y1 = planes[1].real.data;
    float* y2 = planes[2].real.data;
    for (size_t i = 0; i < count; ++i) {
        const float y = y0[i];
        const float cb = y1[i];
        const float cr = y2[i];
        y0[i] = y + 1.402f * cr;
        y1[i] = y - 0.34413f * cb - 0.71414f * cr;
        y2[i] = y + 1.772f * cb;
    }
}

} // namespace

void jpeg2000TileScratchReset(Jpeg2000TileScratch& scratch) {
    scratch.components.reset();
    scratch.resolutions.reset();
    scratch.precincts.reset();
    scratch.blocks.reset();
    scratch.nodes.reset();
    scratch.chunks.reset();
    scratch.segments.reset();
    scratch.contributions.reset();
    scratch.joined.reset();
    scratch.blockData.reset();
    scratch.blockSegments.reset();
    scratch.coefficients.reset();
    jpeg2000BlockScratchReset(scratch.block);
    jpeg2000WaveletScratchReset(scratch.wavelet);
    for (Jpeg2000TilePlane& plane : scratch.planes) {
        plane.samples.reset();
        plane.real.reset();
    }
    scratch.planes.reset();
}

void jpeg2000TileExtent(const Jpeg2000Codestream& codestream, uint32_t index, uint32_t* x0, uint32_t* y0, uint32_t* x1,
        uint32_t* y1) {
    const uint64_t p = index % codestream.tilesWide;
    const uint64_t q = index / codestream.tilesWide;
    const uint64_t tx0 = codestream.tileX + p * codestream.tileWidth;
    const uint64_t ty0 = codestream.tileY + q * codestream.tileHeight;
    const uint64_t tx1 = tx0 + codestream.tileWidth;
    const uint64_t ty1 = ty0 + codestream.tileHeight;
    *x0 = uint32_t(tx0 > codestream.imageX ? tx0 : codestream.imageX);
    *y0 = uint32_t(ty0 > codestream.imageY ? ty0 : codestream.imageY);
    *x1 = uint32_t(tx1 < codestream.width ? tx1 : codestream.width);
    *y1 = uint32_t(ty1 < codestream.height ? ty1 : codestream.height);
}

PrStatus jpeg2000TileDecode(const Jpeg2000Codestream& codestream, uint32_t index, uint32_t reduction,
        const PrJpeg2000Limits& limits, uint64_t* work, Jpeg2000TileScratch& scratch) {
    const Jpeg2000Tile& tile = codestream.tiles.data[index];
    const uint32_t componentCount = codestream.components.count;
    jpeg2000TileExtent(codestream, index, &scratch.x0, &scratch.y0, &scratch.x1, &scratch.y1);
    scratch.components.resize(componentCount);
    prMemZero(scratch.components.data, componentCount * sizeof(Jpeg2000TileComponent));
    scratch.resolutions.clear();
    scratch.precincts.clear();
    scratch.blocks.clear();
    scratch.nodes.clear();
    scratch.chunks.clear();
    scratch.segments.clear();
    PrStatus status = build(codestream, tile, limits, scratch);
    if (status != PrStatus_Ok)
        return status;
    // The planes of the tile's components at the reduction.
    uint64_t bytes = 0;
    if (scratch.planes.count < componentCount) {
        const uint32_t first = scratch.planes.count;
        scratch.planes.resize(componentCount);
        prMemZero(scratch.planes.data + first, (componentCount - first) * sizeof(Jpeg2000TilePlane));
    }
    for (uint32_t c = 0; c < componentCount; ++c) {
        const Jpeg2000TileComponent& tc = scratch.components.data[c];
        Jpeg2000TilePlane& plane = scratch.planes.data[c];
        const Jpeg2000Resolution& res = scratch.resolutions.data[tc.firstResolution + tc.coding->levels - reduction];
        plane.x = res.x0;
        plane.y = res.y0;
        plane.width = res.x1 - res.x0;
        plane.height = res.y1 - res.y0;
        const uint64_t count = uint64_t(plane.width) * plane.height;
        bytes += count * (tc.coding->reversible ? 4 : 8);
        if (bytes > limits.workingBytes || count > UINT32_MAX)
            return PrStatus_Limit;
        const uint32_t samples = uint32_t(count);
        plane.samples.resize(samples);
        prMemZero(plane.samples.data, samples * sizeof(int32_t));
        if (!tc.coding->reversible) {
            plane.real.resize(samples);
            prMemZero(plane.real.data, samples * sizeof(float));
        }
    }
    // The packets' data runs through the tile's parts in order, and their headers through PPM's or PPT's.
    Streams streams{};
    if (tile.parts.count == 1) {
        streams.data = tile.parts.data[0].data;
        streams.size = tile.parts.data[0].size;
    } else {
        scratch.joined.clear();
        for (const PrByteView& part : tile.parts)
            scratch.joined.append(part.data, uint32_t(part.size));
        streams.data = scratch.joined.data;
        streams.size = scratch.joined.count;
    }
    streams.packed = tile.hasPacked;
    streams.headers = tile.packed.data;
    streams.headersSize = tile.packed.count;
    const Jpeg2000HeaderParams& global = jpeg2000TileGlobal(codestream, tile);
    streams.startOfPacket = global.startOfPacket;
    streams.endOfPacketHeader = global.endOfPacketHeader;
    PrStatus packets = PrStatus_Ok;
    // A tile of no samples has no data to leave out, and some writers leave out its tile-parts.
    bool empty = true;
    for (uint32_t c = 0; c < componentCount && empty; ++c) {
        const Jpeg2000TileComponent& tc = scratch.components.data[c];
        empty = tc.x0 == tc.x1 || tc.y0 == tc.y1;
    }
    if (!tile.seen)
        packets = empty ? PrStatus_Ok : PrStatus_Truncated;
    else if (streams.size != 0 || streams.packed)
        packets = readPackets(codestream, tile, scratch, streams);
    // A tile's data may end before its last packets, which the codestream leaves out (T.800, B.10.1 allows a tile-part
    // to end at any packet), and is then not an error unless the codestream ended.
    if (packets == PrStatus_Truncated && tile.seen && !codestream.truncated && streams.at >= streams.size)
        packets = PrStatus_Ok;
    for (uint32_t c = 0; c < componentCount; ++c) {
        const uint32_t top = scratch.components.data[c].coding->levels - reduction;
        status = decodeBlocks(scratch, c, top, limits, work);
        if (status == PrStatus_Limit)
            return status;
        if (status != PrStatus_Ok && packets == PrStatus_Ok)
            packets = status;
        inverseTransform(scratch, c, top);
    }
    // The component transform joins the first three components, which have the same extent (T.800, G.1).
    const Jpeg2000TilePlane* planes = scratch.planes.data;
    const bool transform = global.componentTransform && componentCount >= 3 && planes[0].width == planes[1].width &&
        planes[0].width == planes[2].width && planes[0].height == planes[1].height &&
        planes[0].height == planes[2].height;
    const bool reversible = scratch.components.data[0].coding->reversible;
    if (transform && !reversible) {
        for (uint32_t c = 0; c < 3; ++c) {
            Jpeg2000TilePlane& plane = scratch.planes.data[c];
            if (scratch.components.data[c].coding->reversible) {
                const size_t count = size_t(plane.width) * plane.height;
                plane.real.resize(uint32_t(count));
                for (size_t i = 0; i < count; ++i)
                    plane.real.data[i] = float(plane.samples.data[i]);
            }
        }
        inverseComponentTransform(scratch, false);
        for (uint32_t c = 0; c < 3; ++c)
            roundPlane(scratch.planes.data[c]);
    }
    for (uint32_t c = 0; c < componentCount; ++c) {
        if (!scratch.components.data[c].coding->reversible && !(transform && !reversible && c < 3))
            roundPlane(scratch.planes.data[c]);
    }
    if (transform && reversible)
        inverseComponentTransform(scratch, true);
    // The DC level shift of unsigned components, and the components' ranges (T.800, G.1.2).
    for (uint32_t c = 0; c < componentCount; ++c) {
        const PrJpeg2000Component& component = codestream.components.data[c];
        Jpeg2000TilePlane& plane = scratch.planes.data[c];
        const uint32_t precision = component.precision < 31 ? component.precision : 31;
        const int64_t shift = component.isSigned ? 0 : int64_t(1) << (precision - 1);
        const int64_t least = component.isSigned ? -(int64_t(1) << (precision - 1)) : 0;
        const int64_t most = component.isSigned ? (int64_t(1) << (precision - 1)) - 1 : (int64_t(1) << precision) - 1;
        const size_t count = size_t(plane.width) * plane.height;
        for (size_t i = 0; i < count; ++i) {
            const int64_t value = int64_t(plane.samples.data[i]) + shift;
            plane.samples.data[i] = int32_t(value < least ? least : value > most ? most : value);
        }
    }
    return packets;
}

} // namespace pr_impl
