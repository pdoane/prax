// AV1's open bitstream units.

#include "av1/src/av1_obu.h"

namespace pr_impl {

PrStatus av1ObuRead(Av1ObuReader& reader, Av1Obu* out) {
    const uint8_t* bytes = reader.bytes.data;
    const size_t end = reader.bytes.size;
    size_t at = reader.at;
    if (at >= end)
        return PrStatus_NotFound;
    const uint8_t first = bytes[at++];
    if ((first & 0x80) != 0)
        return PrStatus_InvalidData;
    Av1ObuHeader header = {.type = Av1ObuType((first >> 3) & 0xF), .hasExtension = (first & 0x04) != 0};
    const bool hasSize = (first & 0x02) != 0;
    if (header.hasExtension) {
        if (at >= end)
            return PrStatus_Truncated;
        const uint8_t extension = bytes[at++];
        header.temporalId = uint8_t(extension >> 5);
        header.spatialId = uint8_t((extension >> 3) & 3);
    }
    size_t size = end - at;
    if (hasSize) {
        // leb128() (AV1 4.10.5), which a conforming bitstream ends within 8 bytes and 32 bits.
        uint64_t value = 0;
        for (uint32_t i = 0;; ++i) {
            if (i == 8)
                return PrStatus_InvalidData;
            if (at >= end)
                return PrStatus_Truncated;
            const uint8_t byte = bytes[at++];
            value |= uint64_t(byte & 0x7F) << (i * 7);
            if ((byte & 0x80) == 0)
                break;
        }
        if (value > 0xFFFFFFFFu)
            return PrStatus_InvalidData;
        if (value > end - at)
            return PrStatus_Truncated;
        size = size_t(value);
    }
    out->header = header;
    out->payload = PrByteView{bytes + at, size};
    reader.at = at + size;
    return PrStatus_Ok;
}

bool av1ObuInOperatingPoint(const Av1ObuHeader& header, uint32_t operatingPointIdc) {
    if (header.type == Av1ObuType_SequenceHeader || header.type == Av1ObuType_TemporalDelimiter ||
            operatingPointIdc == 0 || !header.hasExtension)
        return true;
    const bool inTemporalLayer = ((operatingPointIdc >> header.temporalId) & 1) != 0;
    const bool inSpatialLayer = ((operatingPointIdc >> (header.spatialId + 8)) & 1) != 0;
    return inTemporalLayer && inSpatialLayer;
}

} // namespace pr_impl
