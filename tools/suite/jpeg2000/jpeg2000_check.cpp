// jpeg2000_check: lib/jpeg2000's decoder over codestreams and files, which the jpeg2000 suite (tools/suite/jpeg2000.py)
// drives, beside the images that they decode to.
//
// `jpeg2000_check <case>...` reads each case, `path@reduction=reference,reference...`, and writes a line of JSON for
// each:
//
//   {"status": the name of the decode's status, or "" for Ok, "peak": [the largest difference of a sample from the
//    reference's, for each component that a reference holds], "mse": [the mean of the squared differences, for each],
//    "error": what kept the decode and the references from being compared, or ""}
//
// Of a codestream, the components that the references hold follow one another: a PGX file holds one, a PGM one and a
// PPM three. Those are the codestream's components at the reduction, as prJpeg2000DecoderReadComponents writes them. Of
// a JP2 or JPX file, a reference is its image, whose red, green and blue are compared with the channels of the file's
// image at the reduction, as prJpeg2000DecoderRead writes them, at 8 bits: a PPM file, or an image of another kind,
// such as a TIFF file, that lib/image decodes.
//
// `jpeg2000_check --bench <path>...` writes a row of the benchmark for each file that decodes: {"engine": "prax",
// "name": the file's name, "time": milliseconds, "counts": ...}, the cost of a read of the whole image, measured as the
// harness measures a benchmark (harnessMeasure).

#include "pr/array.h"
#include "pr/color_profile.h"
#include "pr/color_space.h"
#include "pr/jpeg2000.h"
#include "pr/string_ops.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

#include "tools/harness/harness.h"
#include "tools/harness/image_test.h"

#include <math.h>
#include <stdlib.h>

using namespace harness;
using namespace pr;

namespace {

// The samples of a reference's components, each `width` by `height`.
struct Reference {
    uint32_t width = 0;
    uint32_t height = 0;
    Array<Array<int32_t>> components;
    uint32_t depth = 0;         // the bits of each sample
    bool image = false;         // red, green and blue at 8 bits, of an image that lib/image decodes
};

// Reads the decimal number at `*at` of `text`, after any white space and a PNM file's comments.
uint32_t readNumber(PrStringView text, size_t* at) {
    for (;;) {
        while (*at < text.size && (text.data[*at] == ' ' || text.data[*at] == '\n' || text.data[*at] == '\r' ||
                text.data[*at] == '\t'))
            ++*at;
        if (*at >= text.size || text.data[*at] != '#')
            break;
        while (*at < text.size && text.data[*at] != '\n')
            ++*at;
    }
    uint32_t value = 0;
    while (*at < text.size && text.data[*at] >= '0' && text.data[*at] <= '9')
        value = value * 10 + uint32_t(text.data[(*at)++] - '0');
    return value;
}

// Reads a PGX file: "PG", its byte order, its sign and depth, its width and height, then its samples.
bool readPgx(PrStringView text, Reference* out) {
    if (text.size < 4 || text.data[0] != 'P' || text.data[1] != 'G')
        return false;
    size_t at = 2;
    while (at < text.size && text.data[at] == ' ')
        ++at;
    const bool bigEndian = at + 1 < text.size && text.data[at] == 'M';
    at += 2;
    while (at < text.size && text.data[at] == ' ')
        ++at;
    bool isSigned = false;
    if (at < text.size && (text.data[at] == '+' || text.data[at] == '-'))
        isSigned = text.data[at++] == '-';
    const uint32_t depth = readNumber(text, &at);
    out->depth = depth;
    out->width = readNumber(text, &at);
    out->height = readNumber(text, &at);
    if (at < text.size && text.data[at] == '\r')
        ++at;
    ++at;
    const uint32_t bytes = depth <= 8 ? 1 : depth <= 16 ? 2 : 4;
    const size_t count = size_t(out->width) * out->height;
    if (depth == 0 || at + count * bytes > text.size)
        return false;
    Array<int32_t>& samples = out->components.emplace();
    samples.resize(uint32_t(count));
    const uint8_t* data = reinterpret_cast<const uint8_t*>(text.data + at);
    for (size_t i = 0; i < count; ++i) {
        uint32_t value = 0;
        for (uint32_t b = 0; b < bytes; ++b) {
            const uint32_t byte = data[i * bytes + (bigEndian ? b : bytes - 1 - b)];
            value = (value << 8) | byte;
        }
        int64_t sample = value;
        if (isSigned && depth < 32 && (value >> (bytes * 8 - 1)) != 0)
            sample = int64_t(value) - (int64_t(1) << (bytes * 8));
        samples[uint32_t(i)] = int32_t(sample);
    }
    return true;
}

// Reads a PGM or PPM file, binary of 8 or 16 bits, or text.
bool readPnm(PrStringView text, Reference* out) {
    if (text.size < 3 || text.data[0] != 'P' || text.data[1] < '2' || text.data[1] > '6' || text.data[1] == '4')
        return false;
    const bool binary = text.data[1] >= '5';
    const uint32_t channels = text.data[1] == '2' || text.data[1] == '5' ? 1 : 3;
    size_t at = 2;
    out->width = readNumber(text, &at);
    out->height = readNumber(text, &at);
    const uint32_t most = readNumber(text, &at);
    ++at;
    out->depth = 0;
    while (out->depth < 32 && (uint64_t(1) << out->depth) <= most)
        ++out->depth;
    const uint32_t bytes = most > 255 ? 2 : 1;
    const size_t count = size_t(out->width) * out->height;
    if (binary && at + count * channels * bytes > text.size)
        return false;
    for (uint32_t c = 0; c < channels; ++c)
        out->components.emplace().resize(uint32_t(count));
    const uint8_t* data = reinterpret_cast<const uint8_t*>(text.data + at);
    for (size_t i = 0; i < count; ++i) {
        for (uint32_t c = 0; c < channels; ++c) {
            if (!binary) {
                out->components[c][uint32_t(i)] = int32_t(readNumber(text, &at));
                continue;
            }
            const uint8_t* sample = data + (i * channels + c) * bytes;
            out->components[c][uint32_t(i)] = bytes == 2 ? int32_t(sample[0]) << 8 | sample[1] : sample[0];
        }
    }
    return true;
}

// Decodes an image with lib/image, as red, green and blue at 8 bits.
bool readImage(const char* path, Reference* out) {
    PrTextBuffer bytes = {};
    if (!harnessReadFile(&bytes, path))
        return false;
    PrImageDecoder* decoder = nullptr;
    const PrByteView view = {reinterpret_cast<const uint8_t*>(bytes.data), bytes.size};
    bool read = false;
    if (testDecoderOpen(testCodec(), view, nullptr, &decoder) == PrStatus_Ok) {
        const PrImageInfo& info = *prImageDecoderInfo(decoder);
        out->width = info.extent.x;
        out->height = info.extent.y;
        const size_t count = size_t(out->width) * out->height;
        Array<uint8_t> rgba;
        rgba.resize(uint32_t(count * 4));
        if (testReadRgba8(decoder, 0, false, PrImageAlpha_Straight, rgba.data(), rgba.count()) == PrStatus_Ok) {
            for (uint32_t c = 0; c < 3; ++c) {
                Array<int32_t>& samples = out->components.emplace();
                samples.resize(uint32_t(count));
                for (size_t i = 0; i < count; ++i)
                    samples[uint32_t(i)] = rgba[uint32_t(i * 4 + c)];
            }
            out->image = true;
            out->depth = 8;
            read = true;
        }
    }
    prImageDecoderDestroy(decoder);
    prTextBufferReset(&bytes);
    return read;
}

bool readReference(const char* path, Reference* out) {
    const PrStringView name(path);
    if (prStringEndsWith(name, ".pgx") || prStringEndsWith(name, ".pgm") || prStringEndsWith(name, ".ppm")) {
        PrTextBuffer bytes = {};
        if (!harnessReadFile(&bytes, path))
            return false;
        const PrStringView text = prTextBufferView(&bytes);
        const bool read = prStringEndsWith(name, ".pgx") ? readPgx(text, out) : readPnm(text, out);
        prTextBufferReset(&bytes);
        return read;
    }
    return readImage(path, out);
}

// Compares the samples of one component with a reference's, and appends the peak and the mean squared error. Samples of
// more bits than the reference's lose their low bits.
void compare(const int32_t* samples, uint32_t shift, const Array<int32_t>& reference, PrTextBuffer* peaks, PrTextBuffer* errors) {
    int64_t peak = 0;
    double squares = 0;
    for (uint32_t i = 0; i < reference.count(); ++i) {
        const int64_t difference = int64_t(samples[i] >> shift) - reference[i];
        const int64_t magnitude = difference < 0 ? -difference : difference;
        peak = magnitude > peak ? magnitude : peak;
        squares += double(difference) * double(difference);
    }
    harnessAppendFormat(peaks, "%s%lld", peaks->size != 0 ? ", " : "", static_cast<long long>(peak));
    harnessAppendFormat(errors, "%s%.6f", errors->size != 0 ? ", " : "",
        reference.count() != 0 ? squares / reference.count() : 0.0);
}

// Returns a sample of `precision` bits at `depth` bits.
int32_t rescale(int32_t value, uint32_t precision, uint32_t depth) {
    if (depth == 0 || precision == depth)
        return value;
    if (precision > depth)
        return value >> (precision - depth);
    const int64_t most = (int64_t(1) << depth) - 1;
    return int32_t((int64_t(value) * most + ((int64_t(1) << precision) - 1) / 2) / ((int64_t(1) << precision) - 1));
}

// A decode of a case: the codestream's components and the image's channels, each read once it is wanted. The channels
// of an image in the space of an ICC profile are converted to sRGB, as the references are, by the profile's perceptual
// mapping.
struct Decode {
    PrJpeg2000Decoder* decoder = nullptr;
    uint32_t reduction = 0;
    PrStatus status = PrStatus_Ok;
    Array<Array<int32_t>> planes;
    Array<uint16_t> pixels;
    bool planesRead = false;
    bool pixelsRead = false;

    void manage(const PrJpeg2000Info& info) {
        PrColorProfile* profile = nullptr;
        if (info.color != PrJpeg2000Color_Icc || prColorProfileCreate(info.profile, &profile) != PrStatus_Ok)
            return;
        const uint32_t channels = prColorProfileChannels(profile);
        if (channels == info.colorChannels && (channels == 1 || channels == 3)) {
            for (uint32_t i = 0; i < pixels.count(); i += info.channelCount) {
                double device[3];
                for (uint32_t c = 0; c < channels; ++c)
                    device[c] = pixels[i + c] / double((1u << info.channelPrecision[c]) - 1);
                double xyz[3];
                double rgb[3];
                prColorProfileToXyzD50(profile, PrColorIntent_Perceptual, device, xyz);
                prColorConvert(PrColorSpace_XyzD50, PrColorSpace_Srgb, xyz, rgb);
                for (uint32_t c = 0; c < channels; ++c) {
                    const double value = (channels == 1 ? rgb[1] : rgb[c]) * ((1u << info.channelPrecision[c]) - 1);
                    pixels[i + c] = uint16_t(value < 0 ? 0 : value > 65535 ? 65535 : value + 0.5);
                }
            }
        }
        prColorProfileDestroy(profile);
    }

    bool readPlanes() {
        if (!planesRead) {
            planesRead = true;
            const PrJpeg2000Info& info = *prJpeg2000DecoderInfo(decoder);
            planes.resize(info.componentCount);
            Array<int32_t*> pointers;
            Array<size_t> strides;
            for (uint32_t c = 0; c < info.componentCount; ++c) {
                const PrUVec2 extent = prJpeg2000DecoderComponentExtent(decoder, c, reduction);
                planes[c].resize(extent.x * extent.y);
                pointers.push(planes[c].data());
                strides.push(extent.x);
            }
            status = prJpeg2000DecoderReadComponents(decoder, reduction, pointers.data(), strides.data());
        }
        return status == PrStatus_Ok || status == PrStatus_Truncated;
    }

    bool readPixels() {
        if (!pixelsRead) {
            pixelsRead = true;
            const PrJpeg2000Info& info = *prJpeg2000DecoderInfo(decoder);
            const PrUVec2 extent = prJpeg2000DecoderExtent(decoder, reduction);
            pixels.resize(extent.x * extent.y * info.channelCount);
            status = prJpeg2000DecoderRead(decoder, reduction, pixels.data(), size_t(extent.x) * info.channelCount);
            manage(info);
        }
        return status == PrStatus_Ok || status == PrStatus_Truncated;
    }
};

void run(PrStringView spec) {
    const size_t equals = prStringFindByte(spec, '=');
    const PrStringView head{spec.data, equals};
    const size_t mark = prStringFindByte(head, '@');
    Array<char> path;
    path.append(head.data, uint32_t(mark));
    path.push(0);
    PrTextBuffer bytes = {};
    PrTextBuffer peaks = {};
    PrTextBuffer errors = {};
    PrTextBuffer mismatch = {};
    Decode decode;
    decode.reduction = mark < head.size ? uint32_t(atoi(head.data + mark + 1)) : 0;
    decode.status = PrStatus_Io;
    if (harnessReadFile(&bytes, path.data())) {
        const PrByteView file = {reinterpret_cast<const uint8_t*>(bytes.data), bytes.size};
        decode.status = prJpeg2000DecoderCreate(file, nullptr, &decode.decoder);
    }
    PrStringView rest{};
    if (equals < spec.size)
        rest = PrStringView{spec.data + equals + 1, spec.size - equals - 1};
    uint32_t next = 0;
    while (decode.decoder != nullptr && rest.size != 0 && mismatch.size == 0) {
        const size_t comma = prStringFindByte(rest, ',');
        Array<char> name;
        name.append(rest.data, uint32_t(comma));
        name.push(0);
        rest = comma < rest.size ? PrStringView{rest.data + comma + 1, rest.size - comma - 1} : PrStringView{};
        Reference reference;
        if (!readReference(name.data(), &reference)) {
            prTextBufferAppend(&mismatch, "a reference does not read");
            break;
        }
        const PrJpeg2000Info& info = *prJpeg2000DecoderInfo(decode.decoder);
        const PrUVec2 image = prJpeg2000DecoderExtent(decode.decoder, decode.reduction);
        const bool imageSized = image.x == reference.width && image.y == reference.height;
        for (const Array<int32_t>& samples : reference.components) {
            // A file's image, or an image of the codestream's components that repeat to its extent.
            PrUVec2 extent{0, 0};
            if (next < info.componentCount)
                extent = prJpeg2000DecoderComponentExtent(decode.decoder, next, decode.reduction);
            const bool componentSized = extent.x == reference.width && extent.y == reference.height;
            if (reference.image || (imageSized && (info.isFile || !componentSized))) {
                if (!imageSized) {
                    harnessAppendFormat(&mismatch, "the image is %u by %u, and its reference %u by %u", image.x,
                        image.y, reference.width, reference.height);
                    break;
                }
                if (!decode.readPixels())
                    break;
                const uint32_t channel = info.colorChannels < 3 && (reference.image || info.isFile) ? 0 : next;
                if (channel >= info.channelCount) {
                    prTextBufferAppend(&mismatch, "the references hold more channels than the image");
                    break;
                }
                Array<int32_t> converted;
                converted.resize(image.x * image.y);
                for (uint32_t i = 0; i < converted.count(); ++i) {
                    converted[i] = rescale(decode.pixels[i * info.channelCount + channel],
                        info.channelPrecision[channel], reference.depth);
                }
                compare(converted.data(), 0, samples, &peaks, &errors);
            } else {
                if (next >= info.componentCount) {
                    prTextBufferAppend(&mismatch, "the references hold more components than the codestream");
                    break;
                }
                if (!componentSized) {
                    harnessAppendFormat(&mismatch, "component %u is %u by %u, and its reference %u by %u", next,
                        extent.x, extent.y, reference.width, reference.height);
                    break;
                }
                if (!decode.readPlanes())
                    break;
                const uint32_t precision = info.components[next].precision;
                const uint32_t shift = reference.depth != 0 && reference.depth < precision ? precision - reference.depth : 0;
                compare(decode.planes[next].data(), shift, samples, &peaks, &errors);
            }
            ++next;
        }
        if (decode.status != PrStatus_Ok && decode.status != PrStatus_Truncated)
            break;
    }
    prJpeg2000DecoderDestroy(decode.decoder);
    PrTextBuffer line = {};
    prTextBufferAppend(&line, "{\"status\": ");
    harnessWriteString(&line, decode.status == PrStatus_Ok ? PrStringView("") : prStatusName(decode.status));
    prTextBufferAppend(&line, ", \"peak\": [");
    prTextBufferAppend(&line, prTextBufferView(&peaks));
    prTextBufferAppend(&line, "], \"mse\": [");
    prTextBufferAppend(&line, prTextBufferView(&errors));
    prTextBufferAppend(&line, "], \"error\": ");
    harnessWriteString(&line, prTextBufferView(&mismatch));
    prTextBufferAppend(&line, "}");
    harnessWriteLine(prTextBufferView(&line));
    prTextBufferReset(&line);
    prTextBufferReset(&peaks);
    prTextBufferReset(&errors);
    prTextBufferReset(&mismatch);
    prTextBufferReset(&bytes);
}

void bench(const char* path) {
    PrTextBuffer bytes = {};
    if (!harnessReadFile(&bytes, path))
        return;
    const PrByteView file = {reinterpret_cast<const uint8_t*>(bytes.data), bytes.size};
    PrJpeg2000Decoder* decoder = nullptr;
    if (prJpeg2000DecoderCreate(file, nullptr, &decoder) == PrStatus_Ok) {
        const PrJpeg2000Info& info = *prJpeg2000DecoderInfo(decoder);
        Array<uint16_t> pixels;
        pixels.resize(info.extent.x * info.extent.y * info.channelCount);
        HarnessCounters cost = harnessMeasure([&] {
            (void)prJpeg2000DecoderRead(decoder, 0, pixels.data(), size_t(info.extent.x) * info.channelCount);
        });
        HarnessCounts counts{};
        harnessCountsAdd(&counts, "time", cost);
        PrTextBuffer row = {};
        prTextBufferAppend(&row, "{\"engine\": \"prax\", \"name\": ");
        harnessWriteString(&row, harnessFileName(path));
        harnessAppendFormat(&row, ", \"time\": %.6f", cost.millis);
        harnessCountsWrite(&counts, &row);
        prTextBufferAppend(&row, "}");
        harnessWriteLine(prTextBufferView(&row));
        prTextBufferReset(&row);
    }
    prJpeg2000DecoderDestroy(decoder);
    prTextBufferReset(&bytes);
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && PrStringView(argv[1]) == "--bench") {
        for (int i = 2; i < argc; ++i)
            bench(argv[i]);
        return 0;
    }
    for (int i = 1; i < argc; ++i)
        run(PrStringView(argv[i]));
    return 0;
}
