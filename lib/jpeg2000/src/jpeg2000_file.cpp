// JPEG 2000's file formats: the boxes of JP2 and JPX files (T.800, Annex I; T.801, Annex M).

#include "jpeg2000/src/jpeg2000_file.h"

#include "pr/float.h"
#include "pr/isobmff.h"
#include "pr/mem.h"

namespace pr_impl {

namespace {

uint32_t readBig(const uint8_t* bytes, uint32_t count) {
    uint32_t value = 0;
    for (uint32_t i = 0; i < count; ++i)
        value = (value << 8) | bytes[i];
    return value;
}

// Reads a colour specification box (T.800, I.5.3.3; T.801, M.11.7). Of several, the first whose method this reads
// holds.
void readColor(PrByteView payload, Jpeg2000File& out, bool* found) {
    if (*found || payload.size < 3)
        return;
    const uint32_t method = payload.data[0];
    if (method == 1 && payload.size >= 7) {
        out.enumeratedSpace = readBig(payload.data + 3, 4);
        switch (out.enumeratedSpace) {
            case 16:
                out.color = PrJpeg2000Color_Srgb;
                break;
            case 17:
                out.color = PrJpeg2000Color_Gray;
                break;
            case 18:
                out.color = PrJpeg2000Color_Sycc;
                break;
            case 12:
                out.color = PrJpeg2000Color_Cmyk;
                break;
            default:
                out.color = PrJpeg2000Color_Unknown;
                break;
        }
        *found = true;
    } else if ((method == 2 || method == 3) && payload.size > 3) {
        out.color = PrJpeg2000Color_Icc;
        out.profile = PrByteView(payload.data + 3, payload.size - 3);
        *found = true;
    }
}

PrStatus readPalette(PrByteView payload, Jpeg2000Palette& palette) {
    if (payload.size < 3)
        return PrStatus_InvalidData;
    palette.entries = readBig(payload.data, 2);
    palette.columns = payload.data[2];
    if (palette.entries == 0 || palette.entries > 1024 || palette.columns == 0 || payload.size < 3 + palette.columns)
        return PrStatus_InvalidData;
    size_t rowBytes = 0;
    for (uint32_t i = 0; i < palette.columns; ++i) {
        const uint32_t depth = payload.data[3 + i];
        palette.precision[i] = uint8_t((depth & 0x7F) + 1);
        palette.isSigned[i] = (depth & 0x80) != 0;
        if (palette.precision[i] > 32)
            return PrStatus_InvalidData;
        rowBytes += (palette.precision[i] + 7u) / 8;
    }
    const uint8_t* at = payload.data + 3 + palette.columns;
    if (size_t(payload.data + payload.size - at) < rowBytes * palette.entries)
        return PrStatus_InvalidData;
    palette.values.resize(palette.entries * palette.columns);
    for (uint32_t e = 0; e < palette.entries; ++e) {
        for (uint32_t i = 0; i < palette.columns; ++i) {
            const uint32_t bytes = (palette.precision[i] + 7u) / 8;
            uint32_t value = readBig(at, bytes);
            at += bytes;
            const uint32_t precision = palette.precision[i];
            if (precision < 32)
                value &= (uint32_t(1) << precision) - 1;
            int32_t signedValue = int32_t(value);
            if (palette.isSigned[i] && precision < 32 && (value >> (precision - 1)) != 0)
                signedValue = int32_t(value) - int32_t(uint32_t(1) << precision);
            palette.values.data[e * palette.columns + i] = signedValue;
        }
    }
    return PrStatus_Ok;
}

// Reads a resolution box's capture or display resolution (T.800, I.5.3.7), in pixels per meter.
PrVec2 readResolution(PrByteView payload) {
    if (payload.size < 10)
        return PrVec2{0, 0};
    const double verticalNumerator = readBig(payload.data, 2);
    const double verticalDenominator = readBig(payload.data + 2, 2);
    const double horizontalNumerator = readBig(payload.data + 4, 2);
    const double horizontalDenominator = readBig(payload.data + 6, 2);
    const int32_t verticalExponent = int8_t(payload.data[8]);
    const int32_t horizontalExponent = int8_t(payload.data[9]);
    if (verticalDenominator == 0 || horizontalDenominator == 0)
        return PrVec2{0, 0};
    return PrVec2{
        float(horizontalNumerator / horizontalDenominator * prF64Pow(10.0, horizontalExponent)),
        float(verticalNumerator / verticalDenominator * prF64Pow(10.0, verticalExponent)),
    };
}

// Reads the boxes of a JP2 header box, or of a JPX codestream header box, which may hold the same.
PrStatus readHeader(PrByteView payload, Jpeg2000File& out, bool* colorFound) {
    PrIsobmffBoxReader reader = prIsobmffBoxReaderCreate(payload);
    PrIsobmffBox box;
    while (prIsobmffBoxReaderNext(&reader, &box)) {
        PrStatus status = PrStatus_Ok;
        switch (box.type) {
            case PR_ISOBMFF_TYPE("ihdr"):
                // The image header (T.800, I.5.3.1): the height, the width, and the number of components.
                if (box.payload.size < 14)
                    return PrStatus_InvalidData;
                out.extent = PrUVec2{readBig(box.payload.data + 4, 4), readBig(box.payload.data, 4)};
                out.componentCount = readBig(box.payload.data + 8, 2);
                break;
            case PR_ISOBMFF_TYPE("colr"):
                readColor(box.payload, out, colorFound);
                break;
            case PR_ISOBMFF_TYPE("pclr"):
                status = readPalette(box.payload, out.palette);
                break;
            case PR_ISOBMFF_TYPE("cmap"): {
                out.mapping.clear();
                for (size_t at = 0; at + 4 <= box.payload.size; at += 4) {
                    const uint8_t* entry = box.payload.data + at;
                    const uint32_t type = entry[2];
                    if (type > 1)
                        return PrStatus_InvalidData;
                    out.mapping.push(Jpeg2000ChannelMapping{
                        uint16_t(readBig(entry, 2)),
                        int16_t(type == 1 ? entry[3] : -1),
                    });
                }
                break;
            }
            case PR_ISOBMFF_TYPE("cdef"): {
                if (box.payload.size < 2)
                    return PrStatus_InvalidData;
                const uint32_t count = readBig(box.payload.data, 2);
                if (box.payload.size < 2 + size_t(count) * 6)
                    return PrStatus_InvalidData;
                out.definitions.clear();
                for (uint32_t i = 0; i < count; ++i) {
                    const uint8_t* entry = box.payload.data + 2 + i * 6;
                    out.definitions.push(Jpeg2000ChannelDefinition{
                        uint16_t(readBig(entry, 2)),
                        Jpeg2000ChannelRole(readBig(entry + 2, 2)), uint16_t(readBig(entry + 4, 2)),
                    });
                }
                break;
            }
            case PR_ISOBMFF_TYPE("res "): {
                PrIsobmffBox inner;
                if (prIsobmffBoxFind(box.payload, PR_ISOBMFF_TYPE("resd"), &inner) ||
                        prIsobmffBoxFind(box.payload, PR_ISOBMFF_TYPE("resc"), &inner))
                    out.pixelsPerMeter = readResolution(inner.payload);
                break;
            }
            default:
                break;
        }
        if (status != PrStatus_Ok)
            return status;
    }
    return PrStatus_Ok;
}

} // namespace

PrStatus jpeg2000FileRead(PrByteView bytes, Jpeg2000File* out) {
    if (bytes.size < sizeof(kJpeg2000FileSignature) || !prMemEquals(bytes.data, kJpeg2000FileSignature,
            sizeof(kJpeg2000FileSignature)))
        return PrStatus_NotSupported;
    PrIsobmffBoxReader reader = prIsobmffBoxReaderCreate(bytes);
    PrIsobmffBox box;
    bool header = false;
    bool colorFound = false;
    bool codestream = false;
    while (prIsobmffBoxReaderNext(&reader, &box)) {
        if (box.type == PR_ISOBMFF_TYPE("jp2h") && !header) {
            header = true;
            const PrStatus status = readHeader(box.payload, *out, &colorFound);
            if (status != PrStatus_Ok)
                return status;
        } else if (box.type == PR_ISOBMFF_TYPE("jp2c") && !codestream) {
            codestream = true;
            out->codestream = box.payload;
        }
    }
    // A codestream box that runs past the file's end holds what there is of it.
    if (!codestream && reader.invalid && reader.at + 8 <= bytes.size) {
        PrIsobmffBoxHeader last;
        const PrByteView rest(bytes.data + reader.at, bytes.size - reader.at);
        if (prIsobmffBoxHeaderRead(rest, &last) == PrStatus_Ok && last.type == PR_ISOBMFF_TYPE("jp2c")) {
            codestream = true;
            out->codestream = PrByteView(rest.data + last.headerBytes, rest.size - last.headerBytes);
        }
    }
    if (!codestream)
        return header ? PrStatus_NotSupported : PrStatus_InvalidData;
    if (out->mapping.count != 0 && out->palette.entries == 0) {
        for (const Jpeg2000ChannelMapping& mapping : out->mapping) {
            if (mapping.column >= 0)
                return PrStatus_InvalidData;
        }
    }
    return PrStatus_Ok;
}

void jpeg2000FileReset(Jpeg2000File& file) {
    file.palette.values.reset();
    file.mapping.reset();
    file.definitions.reset();
}

} // namespace pr_impl
