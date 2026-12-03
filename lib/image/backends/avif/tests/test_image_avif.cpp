// The built-in codec's AVIF images: the conversion of Y'CbCr planes to R'G'B', the composition of transforms, the
// assembly of grids, opaque alpha, and what the codec reports and reads of files that the tests build around lib/av1's
// test vectors.

#include "pr/array.h"
#include "pr/av1.h"
#include "pr/blob.h"
#include "pr/image.h"
#include "pr/image_avif.h"
#include "pr/mem.h"
#include "pr/span.h"

#include "image/backends/avif/src/image_avif_convert.h"
#include "tools/harness/av1_vectors.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

using namespace harness;

using Bytes = Array<uint8_t>;

// ---------------------------------------------------------------------------------------------------------------------
// Planes

// Planes of `extent` that the tests fill, of `bitDepth` bits in samples of `sampleBytes` bytes, with each plane's
// samples in packed rows.
struct TestPlanes {
    AvifPlanes planes = {};
    Array<uint8_t> bytes[3];

    TestPlanes(PrUVec2 extent, uint8_t bitDepth, uint8_t planeCount, PrUVec2 subsampling,
            AvifChroma chroma = AvifChroma_Center, uint8_t sampleBytes = 0) {
        if (sampleBytes == 0)
            sampleBytes = bitDepth > 8 ? 2 : 1;
        planes = AvifPlanes{
            .extent = extent,
            .subsampling = subsampling,
            .bitDepth = bitDepth,
            .sampleBytes = sampleBytes,
            .planeCount = planeCount,
            .chroma = chroma,
        };
        for (uint32_t plane = 0; plane < planeCount; ++plane) {
            const PrUVec2 shift = plane == 0 ? PrUVec2{0, 0} : subsampling;
            const PrUVec2 size = {(extent.x + shift.x) >> shift.x, (extent.y + shift.y) >> shift.y};
            bytes[plane].resize(size.x * size.y * sampleBytes);
            planes.data[plane] = bytes[plane].data();
            planes.strides[plane] = size_t(size.x) * sampleBytes;
        }
    }

    // Sets sample `i` of `plane`, in row order, to `value`.
    void set(uint32_t plane, uint32_t i, uint16_t value) {
        if (planes.sampleBytes == 1)
            bytes[plane][i] = uint8_t(value);
        else
            prMemCopy(bytes[plane].data() + size_t(i) * 2, &value, 2);
    }

    // Sets the samples of `plane` to `values`, in row order.
    void set(uint32_t plane, Span<const uint16_t> values) {
        for (uint32_t i = 0; i < values.count(); ++i)
            set(plane, i, values[i]);
    }

    // Sets every sample of `plane` to `value`.
    void fill(uint32_t plane, uint16_t value) {
        for (uint32_t i = 0; i < bytes[plane].count() / planes.sampleBytes; ++i)
            set(plane, i, value);
    }
};

// Returns the channels of `channels` per pixel, of `sampleBytes` bytes, that `convert` writes for a window of `extent`.
template <typename Convert>
Array<uint16_t> pixelsOf(PrUVec2 extent, uint8_t sampleBytes, uint8_t channels, Convert convert) {
    Array<uint8_t> pixels;
    pixels.resize(extent.x * extent.y * channels * sampleBytes);
    convert(AvifOutput{
        .pixels = {pixels.data(), size_t(extent.x) * channels * sampleBytes, extent},
        .sampleBytes = sampleBytes,
        .channels = channels,
    });
    Array<uint16_t> out;
    for (uint32_t i = 0; i < pixels.count(); i += sampleBytes) {
        uint16_t value = pixels[i];
        if (sampleBytes == 2)
            prMemCopy(&value, pixels.data() + i, 2);
        out.push(value);
    }
    return out;
}

// Converts the window of `planes` at `origin` of `extent` to R'G'B' of `sampleBytes` bytes and returns its channels.
Array<uint16_t> rgbOf(const AvifPlanes& planes, const AvifYcbcr& encoding, uint8_t sampleBytes = 1,
        PrUVec2 origin = {0, 0}, PrUVec2 extent = {0, 0}) {
    if (extent.x == 0)
        extent = planes.extent;
    return pixelsOf(extent, sampleBytes, 3, [&](AvifOutput output) { avifConvertColor(planes, encoding, origin, output); });
}

// Converts the luma of `planes` to gray of `sampleBytes` bytes and returns it.
Array<uint16_t> grayOf(const AvifPlanes& planes, bool fullRange, uint8_t sampleBytes = 1) {
    return pixelsOf(planes.extent, sampleBytes, 1,
        [&](AvifOutput output) { avifConvertLuma(planes, fullRange, {0, 0}, 0, output); });
}

AvifYcbcr ycbcrOf(uint8_t matrix, bool fullRange, uint8_t primaries = 1) {
    AvifYcbcr encoding = {};
    REQUIRE(avifYcbcrFromCicp(matrix, primaries, fullRange, &encoding));
    return encoding;
}

// Returns true if each of `values` is within `tolerance` of the matching one of `expected`.
bool near(Span<const uint16_t> values, Span<const uint16_t> expected, uint32_t tolerance) {
    if (values.count() != expected.count())
        return false;
    for (uint32_t i = 0; i < values.count(); ++i) {
        const uint32_t a = values[i];
        const uint32_t b = expected[i];
        if ((a > b ? a - b : b - a) > tolerance)
            return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Transforms

// An image of distinct pixels, each its index, that the tests move as the transforms do.
struct Moved {
    PrUVec2 extent;
    Array<uint32_t> pixels;
};

Moved pattern(PrUVec2 extent) {
    Moved out = {.extent = extent};
    for (uint32_t i = 0; i < extent.x * extent.y; ++i)
        out.pixels.push(i);
    return out;
}

// Applies `transform` to `image` as ISO/IEC 23008-12 defines it.
Moved apply(const Moved& image, const PrHeifTransform& transform) {
    const PrUVec2 e = image.extent;
    Moved out;
    switch (transform.kind) {
        case PrHeifTransformKind_Crop:
            out.extent = transform.cropExtent;
            for (uint32_t y = 0; y < out.extent.y; ++y) {
                for (uint32_t x = 0; x < out.extent.x; ++x)
                    out.pixels.push(image.pixels[(uint32_t(transform.cropOrigin.y) + y) * e.x +
                        uint32_t(transform.cropOrigin.x) + x]);
            }
            return out;
        case PrHeifTransformKind_Rotate:
            out = image;
            for (uint32_t turn = 0; turn < transform.quarterTurns; ++turn) {
                // A quarter turn counterclockwise: the last column becomes the first row.
                Moved turned = {.extent = {out.extent.y, out.extent.x}};
                for (uint32_t y = 0; y < turned.extent.y; ++y) {
                    for (uint32_t x = 0; x < turned.extent.x; ++x)
                        turned.pixels.push(out.pixels[x * out.extent.x + (out.extent.x - 1 - y)]);
                }
                out = turned;
            }
            return out;
        default:
            out.extent = e;
            for (uint32_t y = 0; y < e.y; ++y) {
                for (uint32_t x = 0; x < e.x; ++x) {
                    const uint32_t row = transform.horizontalAxis ? e.y - 1 - y : y;
                    const uint32_t column = transform.horizontalAxis ? x : e.x - 1 - x;
                    out.pixels.push(image.pixels[row * e.x + column]);
                }
            }
            return out;
    }
}

// Returns the stored window of `view` of `image`, oriented as the view says.
Moved show(const Moved& image, const AvifView& view) {
    Moved window = {.extent = view.extent};
    for (uint32_t y = 0; y < view.extent.y; ++y) {
        for (uint32_t x = 0; x < view.extent.x; ++x)
            window.pixels.push(image.pixels[(view.origin.y + y) * image.extent.x + view.origin.x + x]);
    }
    const bool swaps = prImageOrientationSwapsAxes(view.orientation);
    Moved out = {.extent = swaps ? PrUVec2{view.extent.y, view.extent.x} : view.extent};
    out.pixels.resize(window.pixels.count());
    prImageOrient(PrPixelView{
        reinterpret_cast<const uint8_t*>(window.pixels.data()), window.extent.x * 4,
        window.extent,
    }, 4, view.orientation, PrPixels{reinterpret_cast<uint8_t*>(out.pixels.data()), out.extent.x * 4, out.extent});
    return out;
}

void checkTransforms(PrUVec2 extent, Span<const PrHeifTransform> transforms) {
    Moved expected = pattern(extent);
    for (const PrHeifTransform& transform : transforms)
        expected = apply(expected, transform);
    AvifView view = {};
    REQUIRE(avifViewFromTransforms(extent, transforms.data(), transforms.count(), &view));
    const Moved shown = show(pattern(extent), view);
    CHECK(shown.extent == expected.extent);
    CHECK(shown.pixels == expected.pixels);
}

PrHeifTransform rotation(uint8_t turns) {
    return PrHeifTransform{.kind = PrHeifTransformKind_Rotate, .quarterTurns = turns};
}

PrHeifTransform mirror(bool horizontalAxis) {
    return PrHeifTransform{.kind = PrHeifTransformKind_Mirror, .horizontalAxis = horizontalAxis};
}

PrHeifTransform crop(PrIVec2 origin, PrUVec2 extent) {
    return PrHeifTransform{.kind = PrHeifTransformKind_Crop, .cropOrigin = origin, .cropExtent = extent};
}

// ---------------------------------------------------------------------------------------------------------------------
// Files

void put16(Bytes& out, uint32_t value) {
    out.push(uint8_t(value >> 8));
    out.push(uint8_t(value));
}

void put32(Bytes& out, uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8)
        out.push(uint8_t(value >> shift));
}

void putType(Bytes& out, const char* code) {
    out.append(reinterpret_cast<const uint8_t*>(code), 4);
}

void putText(Bytes& out, const char* text) {
    while (*text != 0)
        out.push(uint8_t(*text++));
    out.push(0);
}

Bytes cat(Span<const Bytes> parts) {
    Bytes out;
    for (const Bytes& part : parts)
        out.append(part.span());
    return out;
}

Bytes box(const char* code, const Bytes& payload) {
    Bytes out;
    put32(out, uint32_t(8 + payload.count()));
    putType(out, code);
    out.append(payload.span());
    return out;
}

Bytes fullBox(const char* code, uint8_t version, uint32_t flags, const Bytes& fields) {
    Bytes out;
    put32(out, uint32_t(version) << 24 | flags);
    out.append(fields.span());
    return box(code, out);
}

// The essential bit of an association with a property.
constexpr uint32_t kEssential = 0x80;

// An item of the file that the builder writes, whose data go in the idat box, in one extent, or split in two.
struct Item {
    uint32_t id;
    const char* type;
    Bytes data;
    Array<uint32_t> properties;     // indices of the builder's properties, from one, with kEssential
    bool split = false;
};

// A reference of `type` from one item to others.
struct Reference {
    const char* type;
    uint32_t from;
    Array<uint32_t> to;
};

// Writes an AVIF of items, properties and references.
struct Builder {
    Array<Item> items;
    Array<Bytes> properties;
    Array<Reference> references;
    uint32_t primary = 1;
    const char* brand = "avif";

    // Adds a property and returns its index, from one.
    uint32_t property(const Bytes& bytes) {
        properties.push(bytes);
        return properties.count();
    }

    // Adds an item of `type` with `data` and the properties `associations`.
    void item(uint32_t id, const char* type, PrByteView data, Span<const uint32_t> associations) {
        Item added = {.id = id, .type = type};
        added.data.append(data);
        added.properties.append(associations);
        items.push(added);
    }

    void reference(const char* type, uint32_t from, Span<const uint32_t> to) {
        Reference added = {.type = type, .from = from};
        added.to.append(to);
        references.push(added);
    }

    Bytes file() const {
        Bytes ftyp;
        putType(ftyp, brand);
        put32(ftyp, 0);
        putType(ftyp, "mif1");
        putType(ftyp, "miaf");
        Bytes hdlr(4);
        putType(hdlr, "pict");
        hdlr.append(Bytes(12).span());
        putText(hdlr, "");
        Bytes pitm;
        put16(pitm, primary);
        Bytes infos;
        put16(infos, items.count());
        Bytes iloc({0x44, 0x40});
        put16(iloc, items.count());
        Bytes idat;
        Bytes ipma;
        put32(ipma, items.count());
        for (const Item& item : items) {
            Bytes infe;
            put16(infe, item.id);
            put16(infe, 0);
            putType(infe, item.type);
            putText(infe, "");
            infos.append(fullBox("infe", 2, 0, infe).span());
            put16(iloc, item.id);
            put16(iloc, 1);
            put16(iloc, 0);
            put32(iloc, 0);
            const uint32_t first = item.split ? item.data.count() / 2 : item.data.count();
            put16(iloc, item.split ? 2 : 1);
            put32(iloc, idat.count());
            put32(iloc, first);
            if (item.split) {
                put32(iloc, idat.count() + first);
                put32(iloc, item.data.count() - first);
            }
            idat.append(item.data.span());
            put16(ipma, item.id);
            ipma.push(uint8_t(item.properties.count()));
            for (uint32_t property : item.properties)
                ipma.push(uint8_t(property));
        }
        Bytes iref;
        for (const Reference& reference : references) {
            Bytes entry;
            put16(entry, reference.from);
            put16(entry, reference.to.count());
            for (uint32_t to : reference.to)
                put16(entry, to);
            iref.append(box(reference.type, entry).span());
        }
        Bytes ipco;
        for (const Bytes& property : properties)
            ipco.append(property.span());
        const Bytes iprp[] = {box("ipco", ipco), fullBox("ipma", 0, 0, ipma)};
        const Bytes children[] = {
            fullBox("hdlr", 0, 0, hdlr),
            fullBox("pitm", 0, 0, pitm),
            fullBox("iinf", 0, 0, infos),
            fullBox("iloc", 1, 0, iloc),
            fullBox("iref", 0, 0, iref),
            box("iprp", cat(iprp)),
            box("idat", idat),
        };
        const Bytes parts[] = {box("ftyp", ftyp), fullBox("meta", 0, 0, cat(children))};
        return cat(parts);
    }
};

Bytes ispe(uint32_t width, uint32_t height) {
    Bytes fields;
    put32(fields, width);
    put32(fields, height);
    return fullBox("ispe", 0, 0, fields);
}

// The av1C record of an 8-bit 4:2:0 sequence of profile 0, without configuration OBUs (AV1-ISOBMFF 2.3.3).
Bytes av1C(bool tenBit = false) {
    return box("av1C", Bytes({0x81, 0x00, uint8_t(tenBit ? 0x4c : 0x0c), 0x00}));
}

Bytes nclx(uint16_t primaries, uint16_t transfer, uint16_t matrix, bool fullRange) {
    Bytes fields;
    putType(fields, "nclx");
    put16(fields, primaries);
    put16(fields, transfer);
    put16(fields, matrix);
    fields.push(fullRange ? 0x80 : 0);
    return box("colr", fields);
}

Bytes auxC() {
    Bytes fields;
    putText(fields, "urn:mpeg:mpegB:cicp:systems:auxiliary:alpha");
    return fullBox("auxC", 0, 0, fields);
}

Bytes clap(uint32_t width, uint32_t height, int32_t horizontal, int32_t vertical, uint32_t denominator) {
    Bytes fields;
    const uint32_t values[] = {width, 1, height, 1, uint32_t(horizontal), denominator, uint32_t(vertical), denominator};
    for (uint32_t value : values)
        put32(fields, value);
    return box("clap", fields);
}

Bytes grid(uint32_t rows, uint32_t columns, uint32_t width, uint32_t height) {
    Bytes data({0, 0, uint8_t(rows - 1), uint8_t(columns - 1)});
    put16(data, width);
    put16(data, height);
    return data;
}

PrByteView view(Span<const uint8_t> bytes) {
    return PrByteView{bytes.data(), bytes.count()};
}

// The image that the AVIF codec alone opens from a file, read in its own format.
struct Opened {
    PrStatus status = PrStatus_Ok;
    PrImageInfo info = {};
    Array<uint8_t> pixels;
    Array<uint8_t> preview;
    PrUVec2 previewExtent = {};
    PrByteView exif = {};
};

Opened openAvif(const Bytes& file) {
    PrImageCodec* codec = prImageAvifCreate();
    PrImageCodecSet* set = prImageCodecSetCreate(&codec, 1);
    PrImageDecoder* decoder = prImageDecoderCreate(set);
    const PrBlob* blob = prBlobCopy(view(file.span()));
    const PrBlobSource* source = prBlobSourceCreateBlob(blob);
    Opened out;
    out.status = prImageDecoderOpen(decoder, source, nullptr);
    if (out.status == PrStatus_Ok) {
        out.info = *prImageDecoderInfo(decoder);
        const uint32_t pixel = prImageFormatSize(&out.info.format);
        out.pixels.resize(out.info.extent.x * out.info.extent.y * pixel);
        out.status = prImageDecoderRead(decoder, 0,
            PrPixels{out.pixels.data(), size_t(out.info.extent.x) * pixel, out.info.extent});
        out.exif = out.info.exif;
        if (out.info.previewCount != 0) {
            out.previewExtent = prImageDecoderPreviewExtent(decoder, 0);
            out.preview.resize(out.previewExtent.x * out.previewExtent.y * pixel);
            CHECK(prImageDecoderPreviewEmbedded(decoder, 0));
            CHECK(prImageDecoderReadPreview(decoder, 0, PrPixels{
                out.preview.data(),
                size_t(out.previewExtent.x) * pixel, out.previewExtent,
            }) == PrStatus_Ok);
        }
    }
    prBlobSourceRelease(source);
    prBlobRelease(blob);
    prImageDecoderDestroy(decoder);
    prImageCodecSetDestroy(set);
    return out;
}

// Decodes `obus` with lib/av1 and converts its window at `origin`, of `extent`, as the codec would, to 8-bit RGB with
// `alpha` bytes of 255 after each pixel.
Array<uint8_t> expected(PrByteView obus, PrUVec2 origin, PrUVec2 extent, const AvifYcbcr& encoding, uint32_t alpha = 0) {
    PrAv1Decoder* decoder = prAv1DecoderCreate(nullptr);
    PrAv1Picture picture = {};
    REQUIRE(prAv1DecoderDecode(decoder, {}, obus, 0, &picture) == PrStatus_Ok);
    AvifPlanes planes = {
        .extent = picture.extent,
        .subsampling = picture.subsampling,
        .bitDepth = picture.bitDepth,
        .sampleBytes = picture.sampleBytes,
        .planeCount = uint8_t(picture.monochrome ? 1 : 3),
    };
    for (uint32_t plane = 0; plane < planes.planeCount; ++plane) {
        planes.data[plane] = picture.planes[plane].bytes;
        planes.strides[plane] = picture.planes[plane].stride;
    }
    const uint32_t pixel = 3 + alpha;
    Array<uint8_t> out;
    out.resize(extent.x * extent.y * pixel);
    const PrPixels output = {out.data(), size_t(extent.x) * pixel, extent};
    avifConvertColor(planes, encoding, origin,
        AvifOutput{.pixels = output, .sampleBytes = 1, .channels = uint8_t(pixel)});
    if (alpha != 0)
        avifFillAlpha(PrImageSample_U8, 3, pixel, output);
    prAv1DecoderDestroy(decoder);
    return out;
}

const PrByteView kStill = {kStillObus, sizeof(kStillObus)};
const PrByteView kSuperres = {kSuperresObus, sizeof(kSuperresObus)};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("each matrix turns the Y'CbCr of pure red back into red, at full and limited range") {
    // Pure red's Y'CbCr: Y' is KR, Cb is -KR / (2 (1 - KB)) and Cr is one half (Rec. ITU-T H.273, equations 33 to 35),
    // which full range scales by 255 and limited range by 219 and 224 about 16 and 128.
    struct System {
        uint8_t matrix;
        float kr;
        float kb;
    };
    const System systems[] = {
        {1, 0.2126f, 0.0722f}, {4, 0.30f, 0.11f}, {5, 0.299f, 0.114f}, {6, 0.299f, 0.114f}, {7, 0.212f, 0.087f},
        {9, 0.2627f, 0.0593f}, {2, 0.299f, 0.114f},
    };
    for (const System& system : systems) {
        const bool ranges[] = {true, false};
        for (const bool full : ranges) {
            CAPTURE(system.matrix);
            CAPTURE(full);
            const float y = system.kr;
            const float cb = -system.kr / (2 * (1 - system.kb));
            const float cr = 0.5f;
            TestPlanes planes({1, 1}, 8, 3, {0, 0});
            planes.fill(0, uint16_t(full ? y * 255 + 0.5f : 16 + y * 219 + 0.5f));
            planes.fill(1, uint16_t(full ? 128 + cb * 255 + 0.5f : 128 + cb * 224 + 0.5f));
            planes.fill(2, uint16_t(full ? 128 + cr * 255 - 0.5f : 128 + cr * 224));
            const uint16_t red[] = {255, 0, 0};
            CHECK(near(rgbOf(planes.planes, ycbcrOf(system.matrix, full)).span(), Span(red), 3));
        }
    }
}

TEST_CASE("limited range maps 16 to 235 onto the whole range, and clamps what lies beyond it") {
    TestPlanes planes({4, 1}, 8, 1, {1, 1});
    const uint16_t lumas[] = {0, 16, 235, 255};
    planes.set(0, Span(lumas));
    const uint16_t gray[] = {0, 0, 255, 255};
    CHECK(grayOf(planes.planes, false).span() == Span(gray));
    const uint16_t full[] = {0, 16, 235, 255};
    CHECK(grayOf(planes.planes, true).span() == Span(full));
}

TEST_CASE("deep planes convert to the whole range of 16 bits, and one plane repeats its luma in R'G'B'") {
    TestPlanes planes({3, 1}, 10, 1, {1, 1});
    const uint16_t lumas[] = {0, 512, 1023};
    planes.set(0, Span(lumas));
    // 512 of 1023 is 32800.06 of 65535.
    const uint16_t gray[] = {0, 32800, 65535};
    CHECK(grayOf(planes.planes, true, 2).span() == Span(gray));
    const uint16_t rgb[] = {0, 0, 0, 32800, 32800, 32800, 65535, 65535, 65535};
    CHECK(rgbOf(planes.planes, ycbcrOf(6, true), 2).span() == Span(rgb));
}

TEST_CASE("8-bit planes convert the same in samples of 8 bits and of 16, and a value past the bit depth is the largest") {
    TestPlanes narrow({4, 2}, 8, 3, {1, 1});
    TestPlanes wide({4, 2}, 8, 3, {1, 1}, AvifChroma_Center, 2);
    const uint16_t lumas[] = {0, 40, 90, 255, 16, 128, 200, 235};
    const uint16_t cbs[] = {30, 220};
    const uint16_t crs[] = {200, 60};
    TestPlanes* both[] = {&narrow, &wide};
    for (TestPlanes* planes : both) {
        planes->set(0, Span(lumas));
        planes->set(1, Span(cbs));
        planes->set(2, Span(crs));
    }
    CHECK(rgbOf(narrow.planes, ycbcrOf(1, false)) == rgbOf(wide.planes, ycbcrOf(1, false)));

    TestPlanes past({2, 1}, 10, 1, {1, 1});
    const uint16_t values[] = {1023, 4000};
    past.set(0, Span(values));
    const uint16_t gray[] = {255, 255};
    CHECK(grayOf(past.planes, true).span() == Span(gray));
}

TEST_CASE("identity holds G', B' and R' in its planes, and YCgCo holds Y', Cg and Co") {
    TestPlanes gbr({1, 1}, 8, 3, {0, 0});
    gbr.fill(0, 10);
    gbr.fill(1, 20);
    gbr.fill(2, 30);
    const uint16_t identity[] = {30, 10, 20};
    CHECK(rgbOf(gbr.planes, ycbcrOf(0, true)).span() == Span(identity));
    // Limited range scales each of G', B' and R' as it scales luma.
    gbr.fill(0, 16);
    gbr.fill(1, 235);
    gbr.fill(2, 126);
    const uint16_t limited[] = {128, 0, 255};
    CHECK(near(rgbOf(gbr.planes, ycbcrOf(0, false)).span(), Span(limited), 1));

    // Y' of one half with Cg of one quarter is G' of three quarters, and R' and B' of one quarter.
    TestPlanes ycgco({1, 1}, 8, 3, {0, 0});
    ycgco.fill(0, 128);
    ycgco.fill(1, 128 + 64);
    ycgco.fill(2, 128);
    const uint16_t rgb[] = {64, 192, 64};
    CHECK(near(rgbOf(ycgco.planes, ycbcrOf(8, true)).span(), Span(rgb), 1));
}

TEST_CASE("unspecified coefficients are BT.601's, and the chromaticity-derived matrix takes KR and KB from the primaries") {
    AvifYcbcr derived = {};
    REQUIRE(avifYcbcrFromCicp(12, 1, true, &derived));
    // BT.709's primaries derive BT.709's coefficients.
    CHECK(derived.kr == doctest::Approx(0.2126).epsilon(0.001));
    CHECK(derived.kb == doctest::Approx(0.0722).epsilon(0.001));
    REQUIRE(avifYcbcrFromCicp(12, 9, true, &derived));
    CHECK(derived.kr == doctest::Approx(0.2627).epsilon(0.001));
    CHECK(derived.kb == doctest::Approx(0.0593).epsilon(0.001));
    // Unspecified primaries are BT.709's.
    REQUIRE(avifYcbcrFromCicp(12, 2, true, &derived));
    CHECK(derived.kr == doctest::Approx(0.2126).epsilon(0.001));
    // XYZ's blue has no luminance.
    REQUIRE(avifYcbcrFromCicp(12, 10, true, &derived));
    CHECK(derived.kr == doctest::Approx(0.0));
    CHECK(derived.kb == doctest::Approx(0.0));
    AvifYcbcr refused = {};
    const uint8_t matrices[] = {3, 10, 11, 13, 14, 15};
    for (const uint8_t matrix : matrices)
        CHECK_FALSE(avifYcbcrFromCicp(matrix, 1, true, &refused));
    // Reserved primaries have no chromaticities.
    CHECK_FALSE(avifYcbcrFromCicp(12, 3, true, &refused));
}

TEST_CASE("subsampled chroma upsamples bilinearly about its sample position, and repeats its edge") {
    // Identity at full range makes R' the Cr plane's value, so the red channel shows the upsampled Cr directly.
    const auto reds = [](AvifChroma chroma, PrUVec2 extent, PrUVec2 subsampling, Span<const uint16_t> crs) {
        TestPlanes planes(extent, 8, 3, subsampling, chroma);
        planes.set(2, crs);
        const Array<uint16_t> rgb = rgbOf(planes.planes, ycbcrOf(0, true));
        Array<uint16_t> out;
        for (uint32_t i = 0; i < rgb.count(); i += 3)
            out.push(rgb[i]);
        return out;
    };
    const uint16_t row[] = {0, 255};
    // A centered sample: each luma sample is a quarter of a chroma sample from its nearest.
    const uint16_t centered[] = {0, 64, 191, 255};
    CHECK(reds(AvifChroma_Center, {4, 1}, {1, 1}, Span(row)).span() == Span(centered));
    // A left sample lies on the first luma column, and the second is halfway to the next chroma sample.
    const uint16_t cosited[] = {0, 128, 255, 255};
    CHECK(reds(AvifChroma_Left, {4, 1}, {1, 1}, Span(row)).span() == Span(cosited));
    // Down, only a top left sample lies on the first row.
    CHECK(reds(AvifChroma_Left, {1, 4}, {1, 1}, Span(row)).span() == Span(centered));
    CHECK(reds(AvifChroma_TopLeft, {1, 4}, {1, 1}, Span(row)).span() == Span(cosited));
    // 4:2:2 interpolates across alone.
    const uint16_t columns[] = {0, 255, 0, 255};
    const uint16_t across[] = {0, 64, 191, 255, 0, 64, 191, 255};
    CHECK(reds(AvifChroma_Center, {4, 2}, {1, 0}, Span(columns)).span() == Span(across));
}

TEST_CASE("a window converts as the whole planes do, at every origin and extent") {
    // Planes of odd extents, so that the last chroma sample covers one luma sample, with samples that differ
    // everywhere.
    const PrUVec2 extent = {7, 5};
    const AvifChroma chromas[] = {AvifChroma_Center, AvifChroma_Left, AvifChroma_TopLeft};
    const PrUVec2 subsamplings[] = {{1, 1}, {1, 0}, {0, 0}};
    for (const AvifChroma chroma : chromas) {
        for (const PrUVec2 subsampling : subsamplings) {
            TestPlanes planes(extent, 8, 3, subsampling, chroma);
            for (uint32_t plane = 0; plane < 3; ++plane) {
                for (uint32_t i = 0; i < planes.bytes[plane].count(); ++i)
                    planes.set(plane, i, uint16_t((i * 37 + plane * 91) % 256));
            }
            const AvifYcbcr encoding = ycbcrOf(1, true);
            const Array<uint16_t> whole = rgbOf(planes.planes, encoding);
            for (uint32_t y = 0; y < extent.y; ++y) {
                for (uint32_t x = 0; x < extent.x; ++x) {
                    for (uint32_t width = 1; x + width <= extent.x; ++width) {
                        CAPTURE(chroma);
                        CAPTURE(subsampling.x);
                        CAPTURE(subsampling.y);
                        CAPTURE(x);
                        CAPTURE(y);
                        CAPTURE(width);
                        const Array<uint16_t> window = rgbOf(planes.planes, encoding, 1, {x, y}, {width, 1});
                        const Span<const uint16_t> expected(whole.data() + (size_t(y) * extent.x + x) * 3, width * 3);
                        CHECK(window.span() == expected);
                    }
                }
            }
        }
    }
}

TEST_CASE("luma converts to any channel of a pixel, at its own range") {
    TestPlanes planes({3, 1}, 8, 1, {1, 1});
    const uint16_t values[] = {16, 128, 235};
    planes.set(0, Span(values));
    uint8_t pixels[3 * 2] = {};
    const AvifOutput output = {.pixels = {pixels, sizeof(pixels), {3, 1}}, .sampleBytes = 1, .channels = 2};
    avifConvertLuma(planes.planes, false, {0, 0}, 1, output);
    CHECK(pixels[0] == 0);
    CHECK(pixels[1] == 0);
    CHECK(pixels[3] == 130);
    CHECK(pixels[5] == 255);
    avifConvertLuma(planes.planes, true, {0, 0}, 1, output);
    CHECK(pixels[1] == 16);
    CHECK(pixels[5] == 235);
}

TEST_CASE("alpha fills opaque without an alpha image") {
    uint8_t pixels[3 * 2] = {};
    avifFillAlpha(PrImageSample_U8, 1, 2, PrPixels{pixels, sizeof(pixels), {3, 1}});
    const uint8_t filled[] = {0, 255, 0, 255, 0, 255};
    CHECK(Span(pixels) == Span(filled));
    uint16_t wide[2 * 2] = {};
    avifFillAlpha(PrImageSample_U16, 2, 4, PrPixels{reinterpret_cast<uint8_t*>(wide), sizeof(wide), {2, 1}});
    const uint16_t opaque[] = {0, 0xffff, 0, 0xffff};
    CHECK(Span(wide) == Span(opaque));
}

// ---------------------------------------------------------------------------------------------------------------------
// Transforms

TEST_CASE("each rotation and mirror composes into the orientation that shows the image they make") {
    for (uint8_t turns = 0; turns < 4; ++turns) {
        for (int32_t axis = -1; axis < 2; ++axis) {
            CAPTURE(turns);
            CAPTURE(axis);
            Array<PrHeifTransform> transforms;
            if (turns != 0)
                transforms.push(rotation(turns));
            if (axis >= 0)
                transforms.push(mirror(axis == 1));
            checkTransforms({3, 2}, transforms.span());
            // A mirror before the rotation composes as well.
            if (transforms.count() == 2) {
                const PrHeifTransform reversed[] = {transforms[1], transforms[0]};
                checkTransforms({3, 2}, Span(reversed));
            }
        }
    }
}

TEST_CASE("a crop is a window of the stored image, wherever it comes among the transforms") {
    const PrHeifTransform first[] = {crop({1, 1}, {3, 2}), rotation(1), mirror(false)};
    checkTransforms({5, 4}, Span(first));
    // After a quarter turn, the 5x4 image is 4x5, and the crop is of the turned image.
    const PrHeifTransform after[] = {rotation(1), crop({0, 1}, {3, 4}), mirror(true)};
    checkTransforms({5, 4}, Span(after));
    const PrHeifTransform last[] = {rotation(3), mirror(false), crop({1, 2}, {2, 2})};
    checkTransforms({5, 4}, Span(last));
    AvifView view = {};
    const PrHeifTransform outside[] = {rotation(1), crop({0, 0}, {5, 4})};
    CHECK_FALSE(avifViewFromTransforms({5, 4}, outside, 2, &view));
}

// ---------------------------------------------------------------------------------------------------------------------
// Grids

TEST_CASE("a canvas places tiles at their origins, with subsampled chroma, and drops what lies beyond it") {
    // Tiles of 4x2 luma at 4:2:0 in a 2x2 grid of 6x3: the second column and row are cut.
    TestPlanes format({4, 2}, 8, 3, {1, 1}, AvifChroma_Center, 2);
    AvifCanvas canvas = {};
    avifCanvasLayout(canvas, {6, 3}, format.planes);
    CHECK(canvas.planes.strides[0] == 6 * sizeof(uint16_t));
    CHECK(canvas.planes.strides[1] == 3 * sizeof(uint16_t));
    CHECK(avifCanvasBytes({6, 3}, format.planes) == (6 * 3 + 2 * 3 * 2) * sizeof(uint16_t));
    for (uint32_t tile = 0; tile < 4; ++tile) {
        TestPlanes planes({4, 2}, 8, 3, {1, 1}, AvifChroma_Center, 2);
        for (uint32_t plane = 0; plane < 3; ++plane)
            planes.fill(plane, uint16_t(tile * 10 + plane));
        avifCanvasPlace(canvas, planes.planes, {tile % 2 * 4, tile / 2 * 2});
    }
    const uint16_t* luma = reinterpret_cast<const uint16_t*>(canvas.planes.data[0]);
    const uint16_t lumas[] = {0, 0, 0, 0, 10, 10, 0, 0, 0, 0, 10, 10, 20, 20, 20, 20, 30, 30};
    CHECK(Span(luma, 18) == Span(lumas));
    const uint16_t blues[] = {1, 1, 11, 21, 21, 31};
    CHECK(Span(reinterpret_cast<const uint16_t*>(canvas.planes.data[1]), 6) == Span(blues));
    avifCanvasFree(canvas);
}

// ---------------------------------------------------------------------------------------------------------------------
// Files

TEST_CASE("an AVIF reports its extent, its 8-bit RGB and the named space of its code points, and reads its picture") {
    Builder b;
    const uint32_t still[] = {
        b.property(ispe(64, 48)), b.property(av1C()) | kEssential,
        b.property(nclx(1, 13, 6, true)),
    };
    b.item(1, "av01", kStill, Span(still));
    const Opened opened = openAvif(b.file());
    REQUIRE(opened.status == PrStatus_Ok);
    CHECK(opened.info.extent == PrUVec2{64, 48});
    CHECK(opened.info.format.model == PrColorModel_Rgb);
    CHECK(opened.info.format.sample == PrImageSample_U8);
    CHECK(opened.info.format.alpha == PrImageAlpha_None);
    CHECK(opened.info.format.color.encoding == PrImageColorEncoding_Named);
    CHECK(opened.info.format.color.space == PrColorSpace_Srgb);
    CHECK(opened.info.orientation == PrImageOrientation_Identity);
    CHECK(opened.info.previewCount == 0);
    CHECK(opened.pixels == expected(kStill, {0, 0}, {64, 48}, ycbcrOf(6, true)));
}

TEST_CASE("an AVIF's clean aperture is its stored extent, and its rotation and mirror are its orientation") {
    Builder b;
    // A 32x24 aperture whose center is 8 to the right of the picture's and 4 below it: its origin is (24, 16).
    const uint32_t still[] = {
        b.property(ispe(64, 48)), b.property(av1C()) | kEssential,
        b.property(nclx(1, 13, 6, false)), b.property(clap(32, 24, 8, 4, 1)) | kEssential,
        b.property(box("irot", Bytes({1}))) | kEssential, b.property(box("imir", Bytes({0}))) | kEssential,
    };
    b.item(1, "av01", kStill, Span(still));
    const Opened opened = openAvif(b.file());
    REQUIRE(opened.status == PrStatus_Ok);
    CHECK(opened.info.extent == PrUVec2{32, 24});
    // A quarter turn counterclockwise, then a mirror that reverses the columns, flips about the antidiagonal.
    CHECK(opened.info.orientation == PrImageOrientation_Transverse);
    CHECK(opened.pixels == expected(kStill, {24, 16}, {32, 24}, ycbcrOf(6, false)));
}

TEST_CASE("a grid joins its tiles' planes before it converts them, and crops them to its extent") {
    Builder b;
    const uint32_t gridProperties[] = {b.property(ispe(120, 90)), b.property(nclx(1, 13, 1, true))};
    b.item(1, "grid", view(grid(2, 2, 120, 90).span()), Span(gridProperties));
    const uint32_t tile[] = {b.property(ispe(64, 48)), b.property(av1C()) | kEssential};
    for (uint32_t id = 2; id <= 5; ++id)
        b.item(id, "av01", kStill, Span(tile));
    const uint32_t tiles[] = {2, 3, 4, 5};
    b.reference("dimg", 1, Span(tiles));
    const Opened opened = openAvif(b.file());
    REQUIRE(opened.status == PrStatus_Ok);
    CHECK(opened.info.extent == PrUVec2{120, 90});

    // The grid's planes are the tiles' planes side by side.
    PrAv1Decoder* decoder = prAv1DecoderCreate(nullptr);
    PrAv1Picture picture = {};
    REQUIRE(prAv1DecoderDecode(decoder, {}, kStill, 0, &picture) == PrStatus_Ok);
    AvifPlanes planes = {.extent = picture.extent, .subsampling = {1, 1}, .bitDepth = 8, .sampleBytes = 1, .planeCount = 3};
    for (uint32_t plane = 0; plane < 3; ++plane) {
        planes.data[plane] = picture.planes[plane].bytes;
        planes.strides[plane] = picture.planes[plane].stride;
    }
    AvifCanvas canvas = {};
    avifCanvasLayout(canvas, {120, 90}, planes);
    for (uint32_t i = 0; i < 4; ++i)
        avifCanvasPlace(canvas, planes, {i % 2 * 64, i / 2 * 48});
    Array<uint8_t> joined;
    joined.resize(120 * 90 * 3);
    const AvifYcbcr encoding = ycbcrOf(1, true);
    avifConvertColor(canvas.planes, encoding, {0, 0},
        AvifOutput{.pixels = {joined.data(), 120 * 3, {120, 90}}, .sampleBytes = 1, .channels = 3});
    CHECK(opened.pixels == joined);
    avifCanvasFree(canvas);
    prAv1DecoderDestroy(decoder);

    // Tiles of different extents break the grid.
    Builder mixed = b;
    const uint32_t other[] = {mixed.property(ispe(96, 80)), mixed.property(av1C()) | kEssential};
    mixed.items[4].properties = Array<uint32_t>();
    mixed.items[4].properties.append(Span(other));
    mixed.items[4].data = Bytes();
    mixed.items[4].data.append(kSuperres);
    CHECK(openAvif(mixed.file()).status == PrStatus_InvalidData);
}

TEST_CASE("an AVIF's alpha image is its alpha, premultiplied if a prem reference says so") {
    const bool premultiplications[] = {false, true};
    for (const bool premultiplied : premultiplications) {
        Builder b;
        const uint32_t color[] = {
            b.property(ispe(64, 48)), b.property(av1C()) | kEssential,
            b.property(nclx(1, 13, 6, true)),
        };
        b.item(1, "av01", kStill, Span(color));
        const uint32_t alpha[] = {1, 2 | kEssential, b.property(auxC()) | kEssential};
        b.item(2, "av01", kStill, Span(alpha));
        const uint32_t master[] = {1};
        b.reference("auxl", 2, Span(master));
        const uint32_t alphaItem[] = {2};
        if (premultiplied)
            b.reference("prem", 1, Span(alphaItem));
        const Opened opened = openAvif(b.file());
        REQUIRE(opened.status == PrStatus_Ok);
        CHECK(opened.info.format.alpha == (premultiplied ? PrImageAlpha_Premultiplied : PrImageAlpha_Straight));
        // The alpha is the luma of the still picture, at the range of its sequence header, after each pixel's color.
        Array<uint8_t> rgba = expected(kStill, {0, 0}, {64, 48}, ycbcrOf(6, true), 1);
        PrAv1Decoder* decoder = prAv1DecoderCreate(nullptr);
        PrAv1Picture picture = {};
        REQUIRE(prAv1DecoderDecode(decoder, {}, kStill, 0, &picture) == PrStatus_Ok);
        const AvifPlanes luma = {
            .data = {picture.planes[0].bytes},
            .strides = {picture.planes[0].stride},
            .extent = picture.extent,
            .bitDepth = 8,
            .sampleBytes = 1,
            .planeCount = 1,
        };
        avifConvertLuma(luma, picture.color.fullRange, {0, 0}, 3,
            AvifOutput{.pixels = {rgba.data(), 64 * 4, {64, 48}}, .sampleBytes = 1, .channels = 4});
        prAv1DecoderDestroy(decoder);
        CHECK(opened.pixels == rgba);
    }

    // An alpha image of another extent than its color image's is refused when the image opens.
    Builder b;
    const uint32_t color[] = {b.property(ispe(64, 48)), b.property(av1C()) | kEssential};
    b.item(1, "av01", kStill, Span(color));
    const uint32_t alpha[] = {b.property(ispe(32, 24)), 2 | kEssential, b.property(auxC()) | kEssential};
    b.item(2, "av01", kStill, Span(alpha));
    const uint32_t master[] = {1};
    b.reference("auxl", 2, Span(master));
    CHECK(openAvif(b.file()).status == PrStatus_InvalidData);
}

TEST_CASE("a smaller thumbnail of the same orientation is a preview, in the image's format") {
    Builder b;
    const uint32_t master[] = {
        b.property(ispe(96, 80)), b.property(av1C()) | kEssential,
        b.property(nclx(1, 13, 6, true)),
    };
    b.item(1, "av01", kSuperres, Span(master));
    const uint32_t thumbnail[] = {b.property(ispe(64, 48)), 2 | kEssential, 3};
    b.item(2, "av01", kStill, Span(thumbnail));
    const uint32_t of[] = {1};
    b.reference("thmb", 2, Span(of));
    const Opened opened = openAvif(b.file());
    REQUIRE(opened.status == PrStatus_Ok);
    REQUIRE(opened.info.previewCount == 1);
    CHECK(opened.previewExtent == PrUVec2{64, 48});
    CHECK(opened.preview == expected(kStill, {0, 0}, {64, 48}, ycbcrOf(6, true)));

    // A thumbnail that shows in another orientation is not a preview.
    Builder turned = b;
    turned.items[1].properties.push(turned.property(box("irot", Bytes({2}))) | kEssential);
    const Opened other = openAvif(turned.file());
    REQUIRE(other.status == PrStatus_Ok);
    CHECK(other.info.previewCount == 0);
}

TEST_CASE("an AVIF's Exif data is its info's, and its orientation does not apply") {
    Builder b;
    const uint32_t still[] = {b.property(ispe(64, 48)), b.property(av1C()) | kEssential};
    b.item(1, "av01", kStill, Span(still));
    // Big-endian TIFF with one directory entry: the orientation, 6.
    const uint8_t exif[] = {
        0, 0, 0, 0, 'M', 'M', 0, 42, 0, 0, 0, 8, 0, 1, 0x01, 0x12, 0, 3, 0, 0, 0, 1, 0, 6, 0, 0, 0, 0,
        0, 0,
    };
    b.item(2, "Exif", PrByteView{exif, sizeof(exif)}, Span<const uint32_t>());
    const uint32_t described[] = {1};
    b.reference("cdsc", 2, Span(described));
    const Opened opened = openAvif(b.file());
    REQUIRE(opened.status == PrStatus_Ok);
    CHECK(opened.exif.size == sizeof(exif) - 4);
    CHECK(opened.info.orientation == PrImageOrientation_Identity);
}

TEST_CASE("an AVIF is refused for an essential property, an operating point or a matrix that the codec lacks") {
    const auto status = [](const Bytes& extra, bool essential, uint16_t matrix) {
        Builder b;
        Array<uint32_t> properties;
        properties.push(b.property(ispe(64, 48)));
        properties.push(b.property(av1C()) | kEssential);
        properties.push(b.property(nclx(1, 13, matrix, true)));
        if (extra.count() != 0)
            properties.push(b.property(extra) | (essential ? kEssential : 0));
        b.item(1, "av01", kStill, properties.span());
        return openAvif(b.file()).status;
    };
    CHECK(status(Bytes(), false, 6) == PrStatus_Ok);
    CHECK(status(box("frob", Bytes({0})), false, 6) == PrStatus_Ok);
    CHECK(status(box("frob", Bytes({0})), true, 6) == PrStatus_NotSupported);
    // The still picture has one operating point, and one layer.
    CHECK(status(box("a1op", Bytes({0})), true, 6) == PrStatus_Ok);
    CHECK(status(box("a1op", Bytes({1})), true, 6) == PrStatus_InvalidData);
    CHECK(status(box("lsel", Bytes({0, 0})), true, 6) == PrStatus_Ok);
    CHECK(status(box("lsel", Bytes({0xff, 0xff})), true, 6) == PrStatus_Ok);
    CHECK(status(Bytes(), false, 10) == PrStatus_NotSupported);
}

TEST_CASE("the AVIF codec recognizes a HEIF of an AVIF brand, and an image sequence needs a primary image") {
    Builder b;
    const uint32_t still[] = {b.property(ispe(64, 48)), b.property(av1C()) | kEssential};
    b.item(1, "av01", kStill, Span(still));
    b.brand = "avis";
    CHECK(openAvif(b.file()).status == PrStatus_Ok);
    b.brand = "heic";
    CHECK(openAvif(b.file()).status == PrStatus_NotSupported);
    b.brand = "avis";
    b.primary = 0;
    CHECK(openAvif(b.file()).status == PrStatus_NotSupported);
    PrImageCodec* codec = prImageAvifCreate();
    PrImageCodecSet* set = prImageCodecSetCreate(&codec, 1);
    CHECK(prImageCodecSetSupportsType(set, "image/avif"));
    CHECK_FALSE(prImageCodecSetSupportsType(set, "image/heic"));
    prImageCodecSetDestroy(set);
}

TEST_CASE("the AVIF codec recognizes a file type box of any number of brands, as its bytes arrive") {
    Builder b;
    const uint32_t still[] = {b.property(ispe(64, 48)), b.property(av1C()) | kEssential};
    b.item(1, "av01", kStill, Span(still));
    const Bytes original = b.file();
    // The file type box of the builder's file, in place of which the file has one whose avif brand follows a thousand
    // others.
    const uint32_t originalFtypBytes = prMemReadBeU32(original.data());
    Bytes brands;
    putType(brands, "mif1");
    put32(brands, 0);
    for (uint32_t i = 0; i < 1000; ++i)
        putType(brands, "xxxx");
    putType(brands, "avif");
    Bytes file = box("ftyp", brands);
    file.append(original.span().from(originalFtypBytes));

    PrImageCodec* codec = prImageAvifCreate();
    PrImageCodecSet* set = prImageCodecSetCreate(&codec, 1);
    PrImageDecoder* decoder = prImageDecoderCreate(set);
    PrBlobFeed* feed = prBlobFeedCreate(file.count());
    CHECK(prImageDecoderOpen(decoder, prBlobFeedSource(feed), nullptr) == PrStatus_Truncated);
    for (size_t at = 0; at < file.count(); at += 100) {
        const size_t size = file.count() - at < 100 ? file.count() - at : 100;
        prBlobFeedAppend(feed, PrByteView{file.data() + at, size});
        CHECK(prImageDecoderUpdate(decoder) == PrStatus_Truncated);
    }
    prBlobFeedEnd(feed);
    CHECK(prImageDecoderUpdate(decoder) == PrStatus_Ok);
    CHECK(prImageDecoderInfo(decoder)->extent == PrUVec2{64, 48});

    // A file type box past the bytes that recognition may read is past the limits.
    PrImageLimits limits = prImageLimitsDefault();
    limits.headerBytes = 1024;
    CHECK(prImageDecoderOpen(decoder, prBlobFeedSource(feed), &limits) == PrStatus_Limit);
    prBlobFeedDestroy(feed);
    prImageDecoderDestroy(decoder);
    prImageCodecSetDestroy(set);
}

TEST_CASE("an AVIF past the limits is refused") {
    Builder b;
    const uint32_t still[] = {b.property(ispe(64, 48)), b.property(av1C()) | kEssential};
    b.item(1, "av01", kStill, Span(still));
    const Bytes file = b.file();
    PrImageCodec* codec = prImageAvifCreate();
    PrImageCodecSet* set = prImageCodecSetCreate(&codec, 1);
    PrImageDecoder* decoder = prImageDecoderCreate(set);
    const PrBlob* blob = prBlobCopy(view(file.span()));
    const PrBlobSource* source = prBlobSourceCreateBlob(blob);
    PrImageLimits limits = prImageLimitsDefault();
    limits.pixels = 64 * 48 - 1;
    CHECK(prImageDecoderOpen(decoder, source, &limits) == PrStatus_Limit);
    limits = prImageLimitsDefault();
    limits.workingBytes = 64 * 1024;
    CHECK(prImageDecoderOpen(decoder, source, &limits) == PrStatus_Limit);
    // The working bytes that the image reports bound what its read allocates.
    limits = prImageLimitsDefault();
    REQUIRE(prImageDecoderOpen(decoder, source, &limits) == PrStatus_Ok);
    const uint64_t working = prImageDecoderInfo(decoder)->workingBytes;
    limits.workingBytes = working + 64 * 48 * 3;
    REQUIRE(prImageDecoderOpen(decoder, source, &limits) == PrStatus_Ok);
    Array<uint8_t> pixels;
    pixels.resize(64 * 48 * 3);
    CHECK(prImageDecoderRead(decoder, 0, PrPixels{pixels.data(), 64 * 3, {64, 48}}) == PrStatus_Ok);
    prBlobSourceRelease(source);
    prBlobRelease(blob);

    // An image of two extents holds a copy of its data, which its working bytes count, and which the limits bound.
    b.items[0].split = true;
    const Bytes split = b.file();
    blob = prBlobCopy(view(split.span()));
    source = prBlobSourceCreateBlob(blob);
    limits = prImageLimitsDefault();
    REQUIRE(prImageDecoderOpen(decoder, source, &limits) == PrStatus_Ok);
    const uint64_t copied = prImageDecoderInfo(decoder)->workingBytes;
    CHECK(copied >= working + kStill.size);
    CHECK(prImageDecoderRead(decoder, 0, PrPixels{pixels.data(), 64 * 3, {64, 48}}) == PrStatus_Ok);
    limits.workingBytes = copied - 1;
    CHECK(prImageDecoderOpen(decoder, source, &limits) == PrStatus_Limit);
    prBlobSourceRelease(source);
    prBlobRelease(blob);

    // An image and its preview, of other sequences, read in any order within the working bytes that the image reports.
    Builder previewed;
    const uint32_t master[] = {previewed.property(ispe(96, 80)), previewed.property(av1C()) | kEssential};
    previewed.item(1, "av01", kSuperres, Span(master));
    const uint32_t thumbnail[] = {previewed.property(ispe(64, 48)), 2 | kEssential};
    previewed.item(2, "av01", kStill, Span(thumbnail));
    const uint32_t of[] = {1};
    previewed.reference("thmb", 2, Span(of));
    const Bytes withPreview = previewed.file();
    blob = prBlobCopy(view(withPreview.span()));
    source = prBlobSourceCreateBlob(blob);
    limits = prImageLimitsDefault();
    REQUIRE(prImageDecoderOpen(decoder, source, &limits) == PrStatus_Ok);
    limits.workingBytes = prImageDecoderInfo(decoder)->workingBytes + 96 * 80 * 3;
    REQUIRE(prImageDecoderOpen(decoder, source, &limits) == PrStatus_Ok);
    REQUIRE(prImageDecoderInfo(decoder)->previewCount == 1);
    pixels.resize(96 * 80 * 3);
    const PrPixels image{pixels.data(), 96 * 3, {96, 80}};
    const PrPixels preview{pixels.data(), 64 * 3, {64, 48}};
    CHECK(prImageDecoderReadPreview(decoder, 0, preview) == PrStatus_Ok);
    CHECK(prImageDecoderRead(decoder, 0, image) == PrStatus_Ok);
    CHECK(prImageDecoderReadPreview(decoder, 0, preview) == PrStatus_Ok);
    prBlobSourceRelease(source);
    prBlobRelease(blob);
    prImageDecoderDestroy(decoder);
    prImageCodecSetDestroy(set);
}
