// The AVIF codec's stress test (./dev.sh stress image): files of each structure that the codec reads, built around
// aomenc's bitstreams (avif_fixture.h), with each byte flipped and each proper prefix, which the codec fails or decodes
// to an image, and never reads or writes past what it was given. A flip lands in the file's boxes (lib/isobmff), its
// items and properties (lib/heif), or a picture (lib/av1). What the cases cannot see, a read or a write out of bounds,
// the sanitizer build sees: `./dev.sh stress asan image`.

#include "pr/array.h"
#include "pr/blob.h"
#include "pr/image.h"
#include "pr/image_avif.h"
#include "pr/string.h"

#include "image/backends/avif/tests/avif_fixture.h"
#include "tools/harness/av1_vectors.h"
#include "tools/harness/stress.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

constexpr uint8_t kFlips[] = {0x01, 0x80, 0xff};

const PrByteView kStill = {kStillObus, sizeof(kStillObus)};
const PrByteView kSuperres = {kSuperresObus, sizeof(kSuperresObus)};

// A file of the codec's structures, by name.
struct File {
    const char* name;
    Bytes bytes;
};

// The files: a still picture with its color, one with a clean aperture, a rotation and a mirror, a grid of tiles, an
// image with premultiplied alpha, and one with a thumbnail.
Array<File> files() {
    Array<File> out;
    {
        Builder b;
        const uint32_t still[] = {
            b.property(ispe(64, 48)), b.property(av1C()) | kEssential, b.property(nclx(1, 13, 6, true)),
        };
        b.item(1, "av01", kStill, Span(still));
        out.push(File{"still", b.file()});
    }
    {
        Builder b;
        const uint32_t still[] = {
            b.property(ispe(64, 48)), b.property(av1C()) | kEssential, b.property(clap(32, 24, 8, 4, 1)) | kEssential,
            b.property(box("irot", Bytes({1}))) | kEssential, b.property(box("imir", Bytes({0}))) | kEssential,
        };
        b.item(1, "av01", kStill, Span(still));
        out.push(File{"transformed", b.file()});
    }
    {
        Builder b;
        const uint32_t gridProperties[] = {b.property(ispe(120, 90))};
        b.item(1, "grid", view(grid(2, 2, 120, 90).span()), Span(gridProperties));
        const uint32_t tile[] = {b.property(ispe(64, 48)), b.property(av1C()) | kEssential};
        for (uint32_t id = 2; id <= 5; ++id)
            b.item(id, "av01", kStill, Span(tile));
        const uint32_t tiles[] = {2, 3, 4, 5};
        b.reference("dimg", 1, Span(tiles));
        out.push(File{"grid", b.file()});
    }
    {
        Builder b;
        const uint32_t color[] = {b.property(ispe(64, 48)), b.property(av1C()) | kEssential};
        b.item(1, "av01", kStill, Span(color));
        const uint32_t alpha[] = {1, 2 | kEssential, b.property(auxC()) | kEssential};
        b.item(2, "av01", kStill, Span(alpha));
        const uint32_t master[] = {1};
        b.reference("auxl", 2, Span(master));
        const uint32_t alphaItem[] = {2};
        b.reference("prem", 1, Span(alphaItem));
        out.push(File{"alpha", b.file()});
    }
    {
        Builder b;
        const uint32_t master[] = {b.property(ispe(96, 80)), b.property(av1C()) | kEssential};
        b.item(1, "av01", kSuperres, Span(master));
        const uint32_t thumbnail[] = {b.property(ispe(64, 48)), 2 | kEssential};
        b.item(2, "av01", kStill, Span(thumbnail));
        const uint32_t of[] = {1};
        b.reference("thmb", 2, Span(of));
        out.push(File{"thumbnail", b.file()});
    }
    return out;
}

// Releases nothing: the bytes of a blob of avifRead are the caller's.
void keep(void* PR_NULLABLE, PrByteView) {}

// Opens `bytes` and reads the image and its previews. A changed byte can claim a far larger image than the file's own:
// past a million pixels, the image is refused.
PrStatus avifRead(PrImageDecoder* decoder, PrByteView bytes) {
    PrImageLimits limits = prImageLimitsDefault();
    limits.pixels = 1u << 20;
    // The blob does not own the bytes, so that a read past them is a read past their allocation.
    const PrBlob* blob = prBlobCreate(bytes, keep, nullptr);
    const PrBlobSource* source = prBlobSourceCreateBlob(blob);
    prBlobRelease(blob);
    PrStatus status = prImageDecoderOpen(decoder, source, &limits);
    prBlobSourceRelease(source);
    if (status == PrStatus_Ok) {
        const PrImageInfo info = *prImageDecoderInfo(decoder);
        const uint32_t pixel = prImageFormatSize(&info.format);
        Array<uint8_t> pixels(size_t(info.extent.x) * info.extent.y * pixel);
        status = prImageDecoderRead(decoder, 0, PrPixels{pixels.data(), size_t(info.extent.x) * pixel, info.extent});
        for (uint32_t preview = 0; preview < info.previewCount && status == PrStatus_Ok; ++preview) {
            const PrUVec2 extent = prImageDecoderPreviewExtent(decoder, preview);
            pixels.resize(extent.x * extent.y * pixel);
            status = prImageDecoderReadPreview(decoder, preview, PrPixels{pixels.data(), size_t(extent.x) * pixel, extent});
        }
    }
    prImageDecoderClose(decoder);
    return status;
}

// The codec alone, in a decoder of its own.
struct Avif {
    PrImageCodec* codec = prImageAvifCreate();
    PrImageCodecSet* set = prImageCodecSetCreate(&codec, 1);
    PrImageDecoder* decoder = prImageDecoderCreate(set);

    ~Avif() {
        prImageDecoderDestroy(decoder);
        prImageCodecSetDestroy(set);
    }
};

String avifFlips(PrImageDecoder* decoder, const Bytes& file) {
    if (avifRead(decoder, view(file.span())) != PrStatus_Ok)
        return "the file does not decode";
    for (uint32_t at = 0; at < file.count(); ++at) {
        for (uint8_t flip : kFlips) {
            Bytes bytes = file;
            bytes[at] ^= flip;
            avifRead(decoder, view(bytes.span()));
        }
    }
    return {};
}

String avifCut(PrImageDecoder* decoder, const Bytes& file) {
    for (uint32_t size = 0; size < file.count(); ++size) {
        Bytes bytes;
        bytes.append(file.data(), size);
        if (avifRead(decoder, view(bytes.span())) == PrStatus_Ok)
            return format("the prefix of {} bytes reads whole", size);
    }
    return {};
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("image: an AVIF with any byte flipped decodes or fails, and never past what it was given") {
    Avif avif;
    for (const File& file : files()) {
        CAPTURE(file.name);
        CHECK(avifFlips(avif.decoder, file.bytes) == "");
    }
}

TEST_CASE("image: no proper prefix of an AVIF reads whole, and none is read past its end") {
    Avif avif;
    for (const File& file : files()) {
        CAPTURE(file.name);
        CHECK(avifCut(avif.decoder, file.bytes) == "");
    }
}
