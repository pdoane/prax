// JPEG 2000's codestream: its markers and marker segments (T.800, Annex A).

#include "jpeg2000/src/jpeg2000_codestream.h"

#include "pr/mem.h"

namespace pr_impl {

namespace {

// The markers (T.800, Table A.2), and those of T.801's extensions that change how a codestream decodes.
enum {
    Marker_Soc = 0xFF4F,
    Marker_Cap = 0xFF50,
    Marker_Siz = 0xFF51,
    Marker_Cod = 0xFF52,
    Marker_Coc = 0xFF53,
    Marker_Qcd = 0xFF5C,
    Marker_Qcc = 0xFF5D,
    Marker_Rgn = 0xFF5E,
    Marker_Poc = 0xFF5F,
    Marker_Ppm = 0xFF60,
    Marker_Ppt = 0xFF61,
    Marker_Sot = 0xFF90,
    Marker_Sod = 0xFF93,
    Marker_Eoc = 0xFFD9,
    Marker_Dco = 0xFF70,
    Marker_Atk = 0xFF79,
};
typedef uint16_t Marker;

// Reads big-endian fields from a marker segment, and notes reads past its end.
struct Fields {
    const uint8_t* data;
    size_t size;
    size_t at;
    bool overrun;

    uint32_t read(uint32_t bytes) {
        uint32_t value = 0;
        for (uint32_t i = 0; i < bytes; ++i) {
            value <<= 8;
            if (at < size)
                value |= data[at];
            else
                overrun = true;
            ++at;
        }
        return value;
    }

    size_t left() const { return at < size ? size - at : 0; }
};

// Returns true if `marker` is one of T.801's whose segment changes how the codestream decodes.
bool isExtension(Marker marker) {
    return marker >= Marker_Dco && marker <= Marker_Atk;
}

// The default coding: a single precinct of the most size in every resolution.
void defaultPrecincts(Jpeg2000ComponentCoding& coding) {
    for (uint32_t r = 0; r < kJpeg2000MaxResolutions; ++r) {
        coding.precinctWidth[r] = 15;
        coding.precinctHeight[r] = 15;
    }
}

// Reads SPcod or SPcoc into `coding`, with precinct sizes if `precincts`. Returns NotSupported for T.801's wavelets.
PrStatus readComponentCoding(Fields& fields, bool precincts, Jpeg2000ComponentCoding& coding) {
    coding.levels = uint8_t(fields.read(1));
    const uint32_t width = fields.read(1);
    const uint32_t height = fields.read(1);
    coding.blockStyle = Jpeg2000BlockStyle(fields.read(1));
    const uint32_t transform = fields.read(1);
    if (fields.overrun)
        return PrStatus_InvalidData;
    if (coding.levels > kJpeg2000MaxLevels || width > 8 || height > 8 || width + height > 8)
        return PrStatus_InvalidData;
    if (transform > 1 || (coding.blockStyle & 0xC0) != 0)
        return PrStatus_NotSupported;
    coding.blockWidth = uint8_t(width + 2);
    coding.blockHeight = uint8_t(height + 2);
    coding.reversible = transform == 1;
    defaultPrecincts(coding);
    if (precincts) {
        for (uint32_t r = 0; r <= coding.levels; ++r) {
            const uint32_t size = fields.read(1);
            coding.precinctWidth[r] = uint8_t(size & 15);
            coding.precinctHeight[r] = uint8_t(size >> 4);
            // Above the lowest resolution, a precinct holds a code-block's worth of each subband, half its size.
            if (r > 0 && (coding.precinctWidth[r] == 0 || coding.precinctHeight[r] == 0))
                return PrStatus_InvalidData;
        }
        if (fields.overrun)
            return PrStatus_InvalidData;
    }
    return PrStatus_Ok;
}

// Reads Sqcd and SPqcd, or Sqcc and SPqcc, which take the rest of the segment.
PrStatus readQuantization(Fields& fields, Jpeg2000ComponentQuantization& quantization) {
    const uint32_t style = fields.read(1);
    quantization = Jpeg2000ComponentQuantization{};
    quantization.style = Jpeg2000Quantization(style & 31);
    quantization.guardBits = uint8_t(style >> 5);
    if (fields.overrun || quantization.style > Jpeg2000Quantization_Expounded)
        return PrStatus_InvalidData;
    const uint32_t bytes = quantization.style == Jpeg2000Quantization_None ? 1 : 2;
    uint32_t count = uint32_t(fields.left() / bytes);
    if (quantization.style == Jpeg2000Quantization_Derived)
        count = count > 1 ? 1 : count;
    if (count == 0 || count > kJpeg2000MaxBands)
        return PrStatus_InvalidData;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t value = fields.read(bytes);
        if (bytes == 1) {
            quantization.exponent[i] = uint8_t(value >> 3);
        } else {
            quantization.exponent[i] = uint8_t(value >> 11);
            quantization.mantissa[i] = uint16_t(value & 0x7FF);
        }
    }
    // A segment that gives fewer subbands than the tile-components have leaves the rest as its last, which lenient
    // decoders accept.
    for (uint32_t i = count; i < kJpeg2000MaxBands; ++i) {
        quantization.exponent[i] = quantization.exponent[count - 1];
        quantization.mantissa[i] = quantization.mantissa[count - 1];
    }
    return PrStatus_Ok;
}

// Prepares the per-component arrays of `params` for `components` components.
void sizeParams(Jpeg2000HeaderParams& params, uint32_t components) {
    params.componentCoding.resizeZeroed(components);
    params.hasComponentCoding.resizeZeroed(components);
    params.componentQuantization.resizeZeroed(components);
    params.hasComponentQuantization.resizeZeroed(components);
    params.roiShift.resizeZeroed(components);
    params.hasRoiShift.resizeZeroed(components);
}

// Reads the marker segment `marker`, of `fields`, into the header parameters `params`, of the main header or a tile's.
PrStatus readParams(const Jpeg2000Codestream& codestream, Marker marker, Fields& fields, Jpeg2000HeaderParams& params,
        RawArray<Jpeg2000PackedSegment>* PR_NULLABLE packed) {
    const uint32_t components = codestream.components.count;
    const uint32_t componentBytes = components < 257 ? 1 : 2;
    switch (marker) {
        case Marker_Cod: {
            const uint32_t style = fields.read(1);
            params.progression = Jpeg2000Progression(fields.read(1));
            params.layers = uint16_t(fields.read(2));
            const uint32_t transform = fields.read(1);
            if (fields.overrun || params.progression > Jpeg2000Progression_Cprl || params.layers == 0)
                return PrStatus_InvalidData;
            if (transform > 1 || (style & ~7u) != 0)
                return PrStatus_NotSupported;
            params.componentTransform = transform == 1;
            params.startOfPacket = (style & 2) != 0;
            params.endOfPacketHeader = (style & 4) != 0;
            params.hasCoding = true;
            return readComponentCoding(fields, (style & 1) != 0, params.coding);
        }
        case Marker_Coc: {
            const uint32_t component = fields.read(componentBytes);
            const uint32_t style = fields.read(1);
            if (fields.overrun || component >= components)
                return PrStatus_InvalidData;
            params.hasComponentCoding.data[component] = true;
            return readComponentCoding(fields, (style & 1) != 0, params.componentCoding.data[component]);
        }
        case Marker_Qcd:
            params.hasQuantization = true;
            return readQuantization(fields, params.quantization);
        case Marker_Qcc: {
            const uint32_t component = fields.read(componentBytes);
            if (fields.overrun || component >= components)
                return PrStatus_InvalidData;
            params.hasComponentQuantization.data[component] = true;
            return readQuantization(fields, params.componentQuantization.data[component]);
        }
        case Marker_Rgn: {
            const uint32_t component = fields.read(componentBytes);
            const uint32_t style = fields.read(1);
            const uint32_t shift = fields.read(1);
            if (fields.overrun || component >= components || style != 0 || shift > 37)
                return PrStatus_InvalidData;
            params.roiShift.data[component] = uint8_t(shift);
            params.hasRoiShift.data[component] = true;
            return PrStatus_Ok;
        }
        case Marker_Poc: {
            const uint32_t entry = 5 + 2 * componentBytes;
            while (fields.left() >= entry) {
                Jpeg2000ProgressionChange change{};
                change.resolutionStart = fields.read(1);
                change.componentStart = fields.read(componentBytes);
                change.layerEnd = fields.read(2);
                change.resolutionEnd = fields.read(1);
                change.componentEnd = fields.read(componentBytes);
                change.progression = Jpeg2000Progression(fields.read(1));
                // A component end of 0 in one byte is 256.
                if (change.componentEnd == 0 && componentBytes == 1)
                    change.componentEnd = 256;
                if (change.componentEnd > components)
                    change.componentEnd = components;
                if (change.progression > Jpeg2000Progression_Cprl)
                    return PrStatus_InvalidData;
                params.changes.push(change);
            }
            return fields.left() == 0 ? PrStatus_Ok : PrStatus_InvalidData;
        }
        case Marker_Ppt:
            if (packed == nullptr || fields.left() < 1)
                return PrStatus_InvalidData;
            packed->push(Jpeg2000PackedSegment{fields.read(1), PrByteView(fields.data + 1, fields.size - 1)});
            return PrStatus_Ok;
        default:
            return PrStatus_Ok;
    }
}

PrStatus readSiz(Fields& fields, const PrJpeg2000Limits& limits, Jpeg2000Codestream& out) {
    const uint32_t capabilities = fields.read(2);
    out.width = fields.read(4);
    out.height = fields.read(4);
    out.imageX = fields.read(4);
    out.imageY = fields.read(4);
    out.tileWidth = fields.read(4);
    out.tileHeight = fields.read(4);
    out.tileX = fields.read(4);
    out.tileY = fields.read(4);
    const uint32_t count = fields.read(2);
    if (fields.overrun)
        return PrStatus_InvalidData;
    // T.814's high-throughput block coder.
    if ((capabilities & 0x4000) != 0)
        return PrStatus_NotSupported;
    if (out.imageX >= out.width || out.imageY >= out.height || out.tileWidth == 0 || out.tileHeight == 0 ||
            out.tileX > out.imageX || out.tileY > out.imageY || uint64_t(out.tileX) + out.tileWidth <= out.imageX ||
            uint64_t(out.tileY) + out.tileHeight <= out.imageY || count == 0 || count > 16384)
        return PrStatus_InvalidData;
    if (uint64_t(out.width - out.imageX) * (out.height - out.imageY) > limits.pixels)
        return PrStatus_Limit;
    out.tilesWide = uint32_t((uint64_t(out.width) - out.tileX + out.tileWidth - 1) / out.tileWidth);
    out.tilesHigh = uint32_t((uint64_t(out.height) - out.tileY + out.tileHeight - 1) / out.tileHeight);
    // A tile-part names its tile in 16 bits.
    if (uint64_t(out.tilesWide) * out.tilesHigh > 65535)
        return PrStatus_InvalidData;
    out.components.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t sign = fields.read(1);
        const uint32_t dx = fields.read(1);
        const uint32_t dy = fields.read(1);
        if (fields.overrun || (sign & 0x7F) > 37 || dx == 0 || dy == 0)
            return PrStatus_InvalidData;
        const uint64_t x0 = (uint64_t(out.imageX) + dx - 1) / dx;
        const uint64_t y0 = (uint64_t(out.imageY) + dy - 1) / dy;
        const uint64_t x1 = (uint64_t(out.width) + dx - 1) / dx;
        const uint64_t y1 = (uint64_t(out.height) + dy - 1) / dy;
        out.components.data[i] = PrJpeg2000Component{
            .extent = PrUVec2{uint32_t(x1 - x0), uint32_t(y1 - y0)},
            .subsampling = PrUVec2{dx, dy},
            .precision = uint8_t((sign & 0x7F) + 1),
            .isSigned = (sign & 0x80) != 0,
        };
    }
    out.tiles.resizeZeroed(out.tilesWide * out.tilesHigh);
    for (uint32_t i = 0; i < out.tiles.count; ++i)
        out.tiles.data[i].index = i;
    sizeParams(out.main, count);
    defaultPrecincts(out.main.coding);
    return PrStatus_Ok;
}

// Joins the data of PPM's or PPT's marker segments in the order of their indexes, Zppm or Zppt (T.800, A.7.4, A.7.5).
void joinPacked(RawArray<Jpeg2000PackedSegment>& segments, RawArray<uint8_t>& out) {
    for (uint32_t i = 1; i < segments.count; ++i) {
        const Jpeg2000PackedSegment segment = segments.data[i];
        uint32_t at = i;
        for (; at > 0 && segments.data[at - 1].order > segment.order; --at)
            segments.data[at] = segments.data[at - 1];
        segments.data[at] = segment;
    }
    for (const Jpeg2000PackedSegment& segment : segments)
        out.append(segment.bytes.data, uint32_t(segment.bytes.size));
}

// Splits PPM's packet headers, which run on from one marker segment to the next, into those of each tile-part (T.800,
// A.7.4).
PrStatus splitPacked(const RawArray<uint8_t>& bytes, RawArray<PrByteView>& out) {
    size_t at = 0;
    while (at < bytes.count) {
        if (bytes.count - at < 4)
            return PrStatus_InvalidData;
        const uint32_t length = uint32_t(bytes.data[at]) << 24 | uint32_t(bytes.data[at + 1]) << 16 |
            uint32_t(bytes.data[at + 2]) << 8 | bytes.data[at + 3];
        at += 4;
        if (length > bytes.count - at)
            return PrStatus_InvalidData;
        out.push(PrByteView(bytes.data + at, length));
        at += length;
    }
    return PrStatus_Ok;
}

} // namespace

void jpeg2000HeaderParamsReset(Jpeg2000HeaderParams& params) {
    params.componentCoding.reset();
    params.hasComponentCoding.reset();
    params.componentQuantization.reset();
    params.hasComponentQuantization.reset();
    params.roiShift.reset();
    params.hasRoiShift.reset();
    params.changes.reset();
}

void jpeg2000CodestreamReset(Jpeg2000Codestream& codestream) {
    for (Jpeg2000Tile& tile : codestream.tiles) {
        jpeg2000HeaderParamsReset(tile.params);
        tile.parts.reset();
        tile.packed.reset();
        tile.pptSegments.reset();
    }
    codestream.tiles.reset();
    codestream.components.reset();
    jpeg2000HeaderParamsReset(codestream.main);
    codestream.packedMain.reset();
    codestream.ppm.reset();
    codestream.ppmSegments.reset();
}

PrStatus jpeg2000CodestreamRead(PrByteView bytes, const PrJpeg2000Limits& limits, Jpeg2000Codestream* out) {
    if (bytes.size < 4 || bytes.data[0] != 0xFF || bytes.data[1] != 0x4F || bytes.data[2] != 0xFF || bytes.data[3] != 0x51)
        return PrStatus_NotSupported;
    size_t at = 2;
    bool main = true;
    bool sawSiz = false;
    Jpeg2000Tile* tile = nullptr;
    uint32_t tilePart = 0;
    while (at + 2 <= bytes.size) {
        const Marker marker = Marker(uint32_t(bytes.data[at]) << 8 | bytes.data[at + 1]);
        at += 2;
        // After the main header, a marker other than a tile-part's ends the tile-parts, as their lengths say.
        if (marker == Marker_Eoc || (!main && marker != Marker_Sot))
            break;
        // The markers 0xFF30 to 0xFF3F have no segment, and a decoder passes them (T.800, A.1.3).
        if (marker >= 0xFF30 && marker <= 0xFF3F)
            continue;
        if (at + 2 > bytes.size)
            return main ? PrStatus_Truncated : PrStatus_Ok;
        const uint32_t length = uint32_t(bytes.data[at]) << 8 | bytes.data[at + 1];
        if (length < 2)
            return PrStatus_InvalidData;
        if (length > bytes.size - at) {
            if (main)
                return PrStatus_Truncated;
            out->truncated = true;
            break;
        }
        Fields fields{bytes.data + at + 2, length - 2u, 0, false};
        const size_t segmentStart = at - 2;
        at += length;
        if (!sawSiz && marker != Marker_Siz)
            return PrStatus_InvalidData;
        if (isExtension(marker) || marker == Marker_Cap)
            return PrStatus_NotSupported;
        PrStatus status = PrStatus_Ok;
        switch (marker) {
            case Marker_Siz:
                if (sawSiz)
                    return PrStatus_InvalidData;
                sawSiz = true;
                status = readSiz(fields, limits, *out);
                break;
            case Marker_Ppm:
                if (!main || fields.left() < 1)
                    return PrStatus_InvalidData;
                out->ppmSegments.push(Jpeg2000PackedSegment{fields.read(1), PrByteView(fields.data + 1, fields.size - 1)});
                break;
            case Marker_Sot: {
                if (main) {
                    if (!out->main.hasCoding || !out->main.hasQuantization)
                        return PrStatus_InvalidData;
                    joinPacked(out->ppmSegments, out->ppm);
                    status = splitPacked(out->ppm, out->packedMain);
                    if (status != PrStatus_Ok)
                        return status;
                    main = false;
                }
                const uint32_t index = fields.read(2);
                const uint32_t partLength = fields.read(4);
                fields.read(2);
                if (fields.overrun || index >= out->tiles.count)
                    return PrStatus_InvalidData;
                tile = &out->tiles.data[index];
                if (!tile->seen)
                    sizeParams(tile->params, out->components.count);
                tile->seen = true;
                // The tile-part's header runs to SOD, and its data to the length that SOT gives, or to the end.
                size_t end = partLength == 0 ? bytes.size : segmentStart + partLength;
                if (partLength != 0 && partLength < length + 2)
                    return PrStatus_InvalidData;
                if (end > bytes.size) {
                    end = bytes.size;
                    out->truncated = true;
                }
                while (at + 2 <= end) {
                    const Marker inner = Marker(uint32_t(bytes.data[at]) << 8 | bytes.data[at + 1]);
                    at += 2;
                    if (inner == Marker_Sod)
                        break;
                    if (at + 2 > end)
                        return PrStatus_InvalidData;
                    const uint32_t innerLength = uint32_t(bytes.data[at]) << 8 | bytes.data[at + 1];
                    if (innerLength < 2 || innerLength > end - at)
                        return PrStatus_InvalidData;
                    if (isExtension(inner))
                        return PrStatus_NotSupported;
                    Fields innerFields{bytes.data + at + 2, innerLength - 2u, 0, false};
                    at += innerLength;
                    status = readParams(*out, inner, innerFields, tile->params, &tile->pptSegments);
                    if (status != PrStatus_Ok)
                        return status;
                }
                if (at > end) {
                    out->truncated = true;
                    at = end;
                }
                tile->parts.push(PrByteView(bytes.data + at, end - at));
                // PPM's headers of this tile-part follow those of the tile's parts before it.
                if (tilePart < out->packedMain.count) {
                    const PrByteView headers = out->packedMain.data[tilePart];
                    for (size_t i = 0; i < headers.size; ++i)
                        tile->packed.push(headers.data[i]);
                    tile->hasPacked = true;
                } else if (out->packedMain.count != 0) {
                    return PrStatus_InvalidData;
                }
                ++tilePart;
                at = end;
                break;
            }
            default:
                status = readParams(*out, marker, fields, out->main, nullptr);
                break;
        }
        if (status != PrStatus_Ok)
            return status;
    }
    if (main)
        return sawSiz ? PrStatus_Truncated : PrStatus_InvalidData;
    for (Jpeg2000Tile& each : out->tiles) {
        if (each.pptSegments.count != 0) {
            joinPacked(each.pptSegments, each.packed);
            each.hasPacked = true;
        }
    }
    return PrStatus_Ok;
}

const Jpeg2000ComponentCoding& jpeg2000TileCoding(const Jpeg2000Codestream& codestream, const Jpeg2000Tile& tile,
        uint32_t component) {
    if (tile.params.hasComponentCoding.count > component && tile.params.hasComponentCoding.data[component])
        return tile.params.componentCoding.data[component];
    if (tile.params.hasCoding)
        return tile.params.coding;
    if (codestream.main.hasComponentCoding.data[component])
        return codestream.main.componentCoding.data[component];
    return codestream.main.coding;
}

const Jpeg2000ComponentQuantization& jpeg2000TileQuantization(const Jpeg2000Codestream& codestream, const Jpeg2000Tile& tile,
        uint32_t component) {
    if (tile.params.hasComponentQuantization.count > component && tile.params.hasComponentQuantization.data[component])
        return tile.params.componentQuantization.data[component];
    if (tile.params.hasQuantization)
        return tile.params.quantization;
    if (codestream.main.hasComponentQuantization.data[component])
        return codestream.main.componentQuantization.data[component];
    return codestream.main.quantization;
}

uint32_t jpeg2000TileRoiShift(const Jpeg2000Codestream& codestream, const Jpeg2000Tile& tile, uint32_t component) {
    if (tile.params.hasRoiShift.count > component && tile.params.hasRoiShift.data[component])
        return tile.params.roiShift.data[component];
    return codestream.main.roiShift.data[component];
}

const Jpeg2000HeaderParams& jpeg2000TileGlobal(const Jpeg2000Codestream& codestream, const Jpeg2000Tile& tile) {
    return tile.params.hasCoding ? tile.params : codestream.main;
}

const RawArray<Jpeg2000ProgressionChange>& jpeg2000TileChanges(const Jpeg2000Codestream& codestream, const Jpeg2000Tile& tile) {
    return tile.params.changes.count != 0 ? tile.params.changes : codestream.main.changes;
}

} // namespace pr_impl
