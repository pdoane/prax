// JPEG 2000: the decoder of codestreams and files, and the channels of their images.

#include "pr/jpeg2000.h"

#include "pr/alloc.h"
#include "pr/float.h"
#include "pr/mem.h"
#include "pr/raw_array.h"

#include "jpeg2000/src/jpeg2000_codestream.h"
#include "jpeg2000/src/jpeg2000_file.h"
#include "jpeg2000/src/jpeg2000_tile.h"

namespace pr_impl {

// A channel that a read writes: a component, or a palette's column that a component indexes, and its samples' bits.
struct Jpeg2000Channel {
    uint32_t component;
    int32_t column;
    uint8_t precision;
    bool isSigned;
};

struct Jpeg2000Decoder {
    PrJpeg2000Limits limits;
    Jpeg2000Codestream codestream;
    Jpeg2000File file;
    PrJpeg2000Info info;
    RawArray<Jpeg2000Channel> channels;
    RawArray<uint8_t> channelPrecision;
    RawArray<uint32_t> columns;     // by a tile's pixel, the sample of a component that it repeats
    Jpeg2000TileScratch scratch;
};

namespace {

uint32_t ceilShift(uint64_t value, uint32_t shift) {
    return uint32_t((value + (uint64_t(1) << shift) - 1) >> shift);
}

// Returns the color channels of a color space, from its profile's color space if it has one (ICC.1, 7.2.6).
uint32_t colorChannels(const Jpeg2000File& file, uint32_t available) {
    switch (file.color) {
        case PrJpeg2000Color_Gray:
            return 1;
        case PrJpeg2000Color_Srgb:
        case PrJpeg2000Color_Sycc:
            return 3;
        case PrJpeg2000Color_Cmyk:
            return 4;
        case PrJpeg2000Color_Icc:
            if (file.profile.size >= 20) {
                const uint8_t* space = file.profile.data + 16;
                if (prMemEquals(space, "GRAY", 4))
                    return 1;
                if (prMemEquals(space, "CMYK", 4))
                    return 4;
                if (space[1] == 'C' && space[2] == 'L' && space[3] == 'R') {
                    const uint32_t digit = space[0];
                    if (digit >= '2' && digit <= '9')
                        return digit - '0';
                    if (digit >= 'A' && digit <= 'F')
                        return digit - 'A' + 10;
                }
            }
            return available >= 3 ? 3 : 1;
        default:
            return available >= 3 ? 3 : 1;
    }
}

// Chooses the channels that a read writes, from the file's component mapping and channel definitions.
PrStatus chooseChannels(Jpeg2000Decoder& decoder) {
    const Jpeg2000Codestream& codestream = decoder.codestream;
    const Jpeg2000File& file = decoder.file;
    PrJpeg2000Info& info = decoder.info;
    RawArray<Jpeg2000Channel> all{};
    if (file.mapping.count != 0) {
        for (const Jpeg2000ChannelMapping& mapping : file.mapping) {
            if (mapping.component >= codestream.components.count ||
                    (mapping.column >= 0 && uint32_t(mapping.column) >= file.palette.columns)) {
                all.reset();
                return PrStatus_InvalidData;
            }
            const PrJpeg2000Component& component = codestream.components.data[mapping.component];
            all.push(Jpeg2000Channel{
                .component = mapping.component,
                .column = mapping.column,
                .precision = mapping.column >= 0 ? file.palette.precision[mapping.column] : component.precision,
                .isSigned = mapping.column >= 0 ? file.palette.isSigned[mapping.column] : component.isSigned,
            });
        }
    } else {
        for (uint32_t c = 0; c < codestream.components.count; ++c) {
            const PrJpeg2000Component& component = codestream.components.data[c];
            all.push(Jpeg2000Channel{c, -1, component.precision, component.isSigned});
        }
    }
    decoder.channels.clear();
    info.alpha = PrJpeg2000Alpha_None;
    if (!info.isFile) {
        // A codestream alone says nothing of its components' roles: each is a channel.
        decoder.channels.append(all.data, all.count);
        info.colorChannels = all.count;
    } else if (file.definitions.count != 0) {
        // The color channels in the order of their association, then the first opacity of the whole image.
        const uint32_t wanted = colorChannels(file, all.count);
        for (uint32_t color = 1; color <= wanted; ++color) {
            for (const Jpeg2000ChannelDefinition& definition : file.definitions) {
                if (definition.role == Jpeg2000ChannelRole_Color && definition.association == color &&
                        definition.channel < all.count) {
                    decoder.channels.push(all.data[definition.channel]);
                    break;
                }
            }
        }
        info.colorChannels = decoder.channels.count;
        for (const Jpeg2000ChannelDefinition& definition : file.definitions) {
            const bool opacity = definition.role == Jpeg2000ChannelRole_Opacity;
            if ((opacity || definition.role == Jpeg2000ChannelRole_Premultiplied) && definition.association == 0 &&
                    definition.channel < all.count) {
                decoder.channels.push(all.data[definition.channel]);
                info.alpha = opacity ? PrJpeg2000Alpha_Straight : PrJpeg2000Alpha_Premultiplied;
                break;
            }
        }
    } else {
        const uint32_t wanted = colorChannels(file, all.count);
        const uint32_t count = wanted < all.count ? wanted : all.count;
        decoder.channels.append(all.data, count);
        info.colorChannels = count;
    }
    all.reset();
    if (info.colorChannels == 0)
        return PrStatus_InvalidData;
    // A space whose channels are not all there is gray, as readers take it.
    if ((info.color == PrJpeg2000Color_Srgb || info.color == PrJpeg2000Color_Sycc) && info.colorChannels < 3) {
        info.color = PrJpeg2000Color_Gray;
        info.colorChannels = 1;
        decoder.channels.erase(1, decoder.channels.count - 1 - (info.alpha != PrJpeg2000Alpha_None ? 1 : 0));
    }
    decoder.channelPrecision.resize(decoder.channels.count);
    for (uint32_t i = 0; i < decoder.channels.count; ++i) {
        const uint8_t precision = decoder.channels.data[i].precision;
        decoder.channelPrecision.data[i] = precision > 16 ? 16 : precision;
    }
    info.channelCount = decoder.channels.count;
    info.channelPrecision = decoder.channelPrecision.data;
    return PrStatus_Ok;
}

// Returns the sample of a channel from its component's sample `value`, unsigned at the channel's precision.
uint32_t channelSample(const Jpeg2000Decoder& decoder, const Jpeg2000Channel& channel, int32_t value) {
    int64_t sample = value;
    if (channel.column >= 0) {
        const Jpeg2000Palette& palette = decoder.file.palette;
        const int64_t entry = sample < 0 ? 0 : sample >= int64_t(palette.entries) ? palette.entries - 1 : sample;
        sample = palette.values.data[entry * palette.columns + uint32_t(channel.column)];
    }
    if (channel.isSigned)
        sample += int64_t(1) << (channel.precision - 1);
    if (channel.precision > 16)
        sample >>= channel.precision - 16;
    const int64_t most = (int64_t(1) << (channel.precision > 16 ? 16 : channel.precision)) - 1;
    return uint32_t(sample < 0 ? 0 : sample > most ? most : sample);
}

// Converts a pixel's three channels from sYCC to sRGB (IEC 61966-2-1, Amendment 1), at `precision` bits.
void syccToRgb(uint16_t* pixel, uint32_t precision) {
    const float half = float(1u << (precision - 1));
    const float most = float((1u << precision) - 1);
    const float y = pixel[0];
    const float cb = float(pixel[1]) - half;
    const float cr = float(pixel[2]) - half;
    const float rgb[3] = {y + 1.402f * cr, y - 0.344136f * cb - 0.714136f * cr, y + 1.772f * cb};
    for (uint32_t i = 0; i < 3; ++i) {
        const float value = rgb[i] < 0 ? 0 : rgb[i] > most ? most : rgb[i];
        pixel[i] = uint16_t(prF32RoundEven(value));
    }
}

// The origin of component `c` at `reduction`.
PrUVec2 componentOrigin(const Jpeg2000Codestream& codestream, uint32_t c, uint32_t reduction) {
    const PrUVec2 subsampling = codestream.components.data[c].subsampling;
    const uint64_t x = (uint64_t(codestream.imageX) + subsampling.x - 1) / subsampling.x;
    const uint64_t y = (uint64_t(codestream.imageY) + subsampling.y - 1) / subsampling.y;
    return PrUVec2{ceilShift(x, reduction), ceilShift(y, reduction)};
}

// Returns the worse of two statuses of a read, of which the image still holds what decoded.
PrStatus worse(PrStatus a, PrStatus b) {
    if (a == PrStatus_Ok)
        return b;
    if (a == PrStatus_Truncated && b == PrStatus_InvalidData)
        return b;
    return a;
}

// Decodes each tile, and gives its planes to `write`. Stops at Limit.
template <typename Write>
PrStatus readTiles(Jpeg2000Decoder& decoder, uint32_t reduction, Write write) {
    if (reduction > decoder.info.reductionCount)
        return PrStatus_OutOfRange;
    const Jpeg2000Codestream& codestream = decoder.codestream;
    uint64_t work = 0;
    PrStatus status = codestream.truncated ? PrStatus_Truncated : PrStatus_Ok;
    for (uint32_t t = 0; t < codestream.tiles.count; ++t) {
        const PrStatus tile = jpeg2000TileDecode(codestream, t, reduction, decoder.limits, &work, decoder.scratch);
        if (tile == PrStatus_Limit || tile == PrStatus_NotSupported)
            return tile;
        status = worse(status, tile);
        write(t);
    }
    return status;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

struct PrJpeg2000Decoder : Jpeg2000Decoder {};

bool prJpeg2000HasSignature(PrByteView bytes) {
    if (bytes.size >= 4 && bytes.data[0] == 0xFF && bytes.data[1] == 0x4F && bytes.data[2] == 0xFF && bytes.data[3] == 0x51)
        return true;
    return bytes.size >= sizeof(kJpeg2000FileSignature) && prMemEquals(bytes.data, kJpeg2000FileSignature,
        sizeof(kJpeg2000FileSignature));
}

PrJpeg2000Limits prJpeg2000LimitsDefault(void) {
    return PrJpeg2000Limits{.pixels = uint64_t(1) << 30, .workingBytes = uint64_t(1) << 30, .work = uint64_t(1) << 37};
}

PrStatus prJpeg2000DecoderCreate(PrByteView bytes, const PrJpeg2000Limits* PR_NULLABLE limits,
        PrJpeg2000Decoder* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    if (!prJpeg2000HasSignature(bytes))
        return PrStatus_NotSupported;
    PrJpeg2000Decoder* decoder = allocZeroed<PrJpeg2000Decoder>();
    decoder->limits = limits != nullptr ? *limits : prJpeg2000LimitsDefault();
    PrByteView codestream = bytes;
    PrStatus status = PrStatus_Ok;
    if (bytes.data[0] != 0xFF) {
        decoder->info.isFile = true;
        status = jpeg2000FileRead(bytes, &decoder->file);
        codestream = decoder->file.codestream;
    }
    if (status == PrStatus_Ok)
        status = jpeg2000CodestreamRead(codestream, decoder->limits, &decoder->codestream);
    if (status == PrStatus_Ok) {
        PrJpeg2000Info& info = decoder->info;
        const Jpeg2000Codestream& cs = decoder->codestream;
        info.extent = PrUVec2{cs.width - cs.imageX, cs.height - cs.imageY};
        info.components = cs.components.data;
        info.componentCount = cs.components.count;
        info.color = decoder->file.color;
        info.enumeratedSpace = decoder->file.enumeratedSpace;
        info.profile = decoder->file.profile;
        info.pixelsPerMeter = decoder->file.pixelsPerMeter;
        info.reductionCount = kJpeg2000MaxLevels;
        for (const Jpeg2000Tile& tile : cs.tiles) {
            for (uint32_t c = 0; c < cs.components.count; ++c) {
                const uint32_t levels = jpeg2000TileCoding(cs, tile, c).levels;
                info.reductionCount = levels < info.reductionCount ? levels : info.reductionCount;
            }
        }
        // A file's image header describes its codestream's image (T.800, I.5.3.1), and one that does not is damaged.
        const Jpeg2000File& file = decoder->file;
        if (file.componentCount != 0 && (file.extent != info.extent || file.componentCount != cs.components.count))
            status = PrStatus_InvalidData;
        else
            status = chooseChannels(*decoder);
    }
    if (status != PrStatus_Ok) {
        prJpeg2000DecoderDestroy(decoder);
        return status;
    }
    *out = decoder;
    return PrStatus_Ok;
}

void prJpeg2000DecoderDestroy(PrJpeg2000Decoder* PR_NULLABLE decoder) {
    if (decoder == nullptr)
        return;
    jpeg2000CodestreamReset(decoder->codestream);
    jpeg2000FileReset(decoder->file);
    jpeg2000TileScratchReset(decoder->scratch);
    decoder->channels.reset();
    decoder->channelPrecision.reset();
    decoder->columns.reset();
    prMemoryFree(decoder);
}

const PrJpeg2000Info* prJpeg2000DecoderInfo(const PrJpeg2000Decoder* decoder) {
    return &decoder->info;
}

PrUVec2 prJpeg2000DecoderExtent(const PrJpeg2000Decoder* decoder, uint32_t reduction) {
    const Jpeg2000Codestream& codestream = decoder->codestream;
    return PrUVec2{
        ceilShift(codestream.width, reduction) - ceilShift(codestream.imageX, reduction),
        ceilShift(codestream.height, reduction) - ceilShift(codestream.imageY, reduction),
    };
}

PrUVec2 prJpeg2000DecoderComponentExtent(const PrJpeg2000Decoder* decoder, uint32_t index, uint32_t reduction) {
    const Jpeg2000Codestream& codestream = decoder->codestream;
    const PrUVec2 subsampling = codestream.components.data[index].subsampling;
    const PrUVec2 origin = componentOrigin(codestream, index, reduction);
    const uint64_t x1 = (uint64_t(codestream.width) + subsampling.x - 1) / subsampling.x;
    const uint64_t y1 = (uint64_t(codestream.height) + subsampling.y - 1) / subsampling.y;
    return PrUVec2{ceilShift(x1, reduction) - origin.x, ceilShift(y1, reduction) - origin.y};
}

PrStatus prJpeg2000DecoderRead(PrJpeg2000Decoder* decoder, uint32_t reduction, uint16_t* samples, size_t stride) {
    const Jpeg2000Codestream& codestream = decoder->codestream;
    const uint32_t channelCount = decoder->channels.count;
    const PrUVec2 extent = prJpeg2000DecoderExtent(decoder, reduction);
    const uint32_t originX = ceilShift(codestream.imageX, reduction);
    const uint32_t originY = ceilShift(codestream.imageY, reduction);
    const bool sycc = decoder->info.color == PrJpeg2000Color_Sycc && decoder->info.colorChannels == 3;
    // Before a tile decodes, the image is the middle of each channel's range, as a code-block that does not decode.
    for (uint32_t y = 0; y < extent.y; ++y) {
        uint16_t* row = samples + y * stride;
        for (uint32_t x = 0; x < extent.x; ++x) {
            for (uint32_t ch = 0; ch < channelCount; ++ch)
                row[x * channelCount + ch] = uint16_t(1u << (decoder->channelPrecision.data[ch] - 1));
        }
    }
    const uint32_t imageX1 = originX + extent.x;
    const uint32_t imageY1 = originY + extent.y;
    const PrStatus status = readTiles(*decoder, reduction, [&](uint32_t) {
        // Each channel's samples of the tile repeat over the pixels that they cover, which reach past the tile's edges
        // when a component's samples are farther apart than one, and to the image's edges for those at its edges.
        for (uint32_t ch = 0; ch < channelCount; ++ch) {
            const Jpeg2000Channel& channel = decoder->channels.data[ch];
            const uint32_t c = channel.component;
            const Jpeg2000TilePlane& plane = decoder->scratch.planes.data[c];
            if (plane.width == 0 || plane.height == 0)
                continue;
            const PrUVec2 subsampling = codestream.components.data[c].subsampling;
            const PrUVec2 origin = componentOrigin(codestream, c, reduction);
            const PrUVec2 end = prJpeg2000DecoderComponentExtent(decoder, c, reduction);
            const auto span = [](uint32_t first, uint32_t count, uint32_t step, uint32_t start, uint32_t stop,
                    uint32_t imageStart, uint32_t imageStop, uint32_t* from, uint32_t* to) {
                const uint64_t low = first == start ? imageStart : uint64_t(first) * step;
                const uint64_t high = first + count == stop ? imageStop : uint64_t(first + count) * step;
                *from = uint32_t(low < imageStart ? imageStart : low);
                *to = uint32_t(high > imageStop ? imageStop : high);
            };
            uint32_t x0;
            uint32_t x1;
            uint32_t y0;
            uint32_t y1;
            span(plane.x, plane.width, subsampling.x, origin.x, origin.x + end.x, originX, imageX1, &x0, &x1);
            span(plane.y, plane.height, subsampling.y, origin.y, origin.y + end.y, originY, imageY1, &y0, &y1);
            if (x0 >= x1 || y0 >= y1)
                continue;
            const uint32_t width = x1 - x0;
            decoder->columns.resize(width);
            for (uint32_t x = 0; x < width; ++x) {
                const int64_t at = int64_t((x0 + x) / subsampling.x) - plane.x;
                decoder->columns.data[x] = uint32_t(at < 0 ? 0 : at >= plane.width ? plane.width - 1 : at);
            }
            for (uint32_t y = y0; y < y1; ++y) {
                const int64_t line = int64_t(y / subsampling.y) - plane.y;
                const uint32_t clamped = uint32_t(line < 0 ? 0 : line >= plane.height ? plane.height - 1 : line);
                const int32_t* from = plane.samples.data + size_t(clamped) * plane.width;
                uint16_t* row = samples + (y - originY) * stride + (x0 - originX) * channelCount + ch;
                for (uint32_t x = 0; x < width; ++x)
                    row[x * channelCount] = uint16_t(channelSample(*decoder, channel, from[decoder->columns.data[x]]));
            }
        }
    });
    if (sycc && status != PrStatus_Limit && status != PrStatus_NotSupported && status != PrStatus_OutOfRange) {
        for (uint32_t y = 0; y < extent.y; ++y) {
            uint16_t* row = samples + y * stride;
            for (uint32_t x = 0; x < extent.x; ++x)
                syccToRgb(row + x * channelCount, decoder->channelPrecision.data[0]);
        }
    }
    return status;
}

PrStatus prJpeg2000DecoderReadComponents(PrJpeg2000Decoder* decoder, uint32_t reduction,
        int32_t* PR_NONNULL const* PR_NONNULL planes, const size_t* strides) {
    const Jpeg2000Codestream& codestream = decoder->codestream;
    for (uint32_t c = 0; c < codestream.components.count; ++c) {
        const PrUVec2 extent = prJpeg2000DecoderComponentExtent(decoder, c, reduction);
        const PrJpeg2000Component& component = codestream.components.data[c];
        const int32_t middle = component.isSigned ? 0 : int32_t(1u << (component.precision < 31 ? component.precision - 1 : 30));
        for (uint32_t y = 0; y < extent.y; ++y) {
            for (uint32_t x = 0; x < extent.x; ++x)
                planes[c][y * strides[c] + x] = middle;
        }
    }
    return readTiles(*decoder, reduction, [&](uint32_t) {
        for (uint32_t c = 0; c < codestream.components.count; ++c) {
            const Jpeg2000TilePlane& plane = decoder->scratch.planes.data[c];
            const PrUVec2 origin = componentOrigin(codestream, c, reduction);
            for (uint32_t y = 0; y < plane.height; ++y) {
                prMemCopy(planes[c] + (plane.y - origin.y + y) * strides[c] + (plane.x - origin.x),
                    plane.samples.data + size_t(y) * plane.width, plane.width * sizeof(int32_t));
            }
        }
    });
}
