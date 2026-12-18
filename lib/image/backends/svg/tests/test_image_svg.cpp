// Tests the SVG image codec: the image size of each document, and the pixels it draws.

#include "pr/image.h"
#include "pr/image_svg.h"
#include "pr/string_ops.h"

#include "tools/harness/harness_textures.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

// A codec set containing only the SVG codec, drawing at `scale` on the shared memory device.
struct SvgSet {
    PrDrawRenderer* rasterizer = harnessMemoryRenderer();
    PrImageCodecSet* set = nullptr;
    PrImageDecoder* decoder = nullptr;

    explicit SvgSet(float scale = 1) {
        PrImageSvgDesc desc{.rasterizer = rasterizer, .scale = scale};
        PrImageCodec* codec = prImageSvgCreate(&desc);
        set = prImageCodecSetCreate(&codec, 1);
        decoder = prImageDecoderCreate(set);
    }
    ~SvgSet() {
        prImageDecoderDestroy(decoder);
        prImageCodecSetDestroy(set);
        prDrawRendererDestroy(rasterizer);
    }

    PrStatus open(PrStringView text) {
        const PrBlob* blob = prBlobCopy(prStringBytes(text));
        const PrBlobSource* source = prBlobSourceCreateBlob(blob);
        prBlobRelease(blob);
        PrStatus status = prImageDecoderOpen(decoder, source, nullptr);
        prBlobSourceRelease(source);
        return status;
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("an svg image takes its natural size, or the default object size fitted to its ratio") {
    SvgSet svg;
    CHECK(prImageCodecSetSupportsType(svg.set, "image/svg+xml"));
    REQUIRE(svg.open("<svg xmlns='http://www.w3.org/2000/svg' width='40' height='20'/>") == PrStatus_Ok);
    CHECK(prImageDecoderInfo(svg.decoder)->extent == PrUVec2{40, 20});
    prImageDecoderClose(svg.decoder);
    // A viewBox gives only an aspect ratio, to which the default object size of 300 by 150 is fitted.
    REQUIRE(svg.open("<?xml version='1.0'?>\n<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 10 10'/>") ==
        PrStatus_Ok);
    CHECK(prImageDecoderInfo(svg.decoder)->extent == PrUVec2{150, 150});
    prImageDecoderClose(svg.decoder);
    REQUIRE(svg.open("<svg xmlns='http://www.w3.org/2000/svg' width='30' viewBox='0 0 3 1'/>") == PrStatus_Ok);
    CHECK(prImageDecoderInfo(svg.decoder)->extent == PrUVec2{30, 10});
    prImageDecoderClose(svg.decoder);
    // Neither non-SVG markup nor an XML document with a non-SVG root opens.
    CHECK(svg.open("<html/>") != PrStatus_Ok);
    CHECK(svg.open("<?xml version='1.0'?><svg xmlns='http://www.w3.org/1999/xhtml'/>") == PrStatus_InvalidData);
}

TEST_CASE("an svg image whose size is far past any image's, or not a number, does not open") {
    SvgSet svg;
    // A width past what a whole number of pixels holds, and one past what a float holds.
    CHECK(svg.open("<svg xmlns='http://www.w3.org/2000/svg' width='4294967808' height='1'/>") == PrStatus_Limit);
    CHECK(svg.open("<svg xmlns='http://www.w3.org/2000/svg' width='1e39' height='1'/>") != PrStatus_Ok);
    // A size within the pixels' range but past the decoder's limit of pixels.
    CHECK(svg.open("<svg xmlns='http://www.w3.org/2000/svg' width='100000' height='100000'/>") == PrStatus_Limit);
    // A width so small that filling a pixel with it takes a scale past what a float holds, and one that does not.
    CHECK(svg.open("<svg xmlns='http://www.w3.org/2000/svg' width='1e-40' height='1'/>") == PrStatus_InvalidData);
    CHECK(svg.open("<svg xmlns='http://www.w3.org/2000/svg' width='1e-30' height='1'/>") == PrStatus_Ok);
}

TEST_CASE("an svg image draws its document into premultiplied pixels, at the codec's scale") {
    SvgSet svg(2);
    REQUIRE(svg.open("<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 4 4' width='4' height='4'>"
        "<rect width='2' height='4' fill='#ff0000'/></svg>") == PrStatus_Ok);
    const PrImageInfo& info = *prImageDecoderInfo(svg.decoder);
    REQUIRE(info.extent == PrUVec2{8, 8});
    CHECK(info.format.alpha == PrImageAlpha_Premultiplied);
    Array<uint8_t> pixels(8 * 8 * 4);
    REQUIRE(prImageDecoderRead(svg.decoder, 0, PrPixels{pixels.data(), 8 * 4, {8, 8}}) == PrStatus_Ok);
    // The left half is the rect, and the right half is transparent.
    const uint8_t* left = &pixels[(4 * 8 + 1) * 4];
    const uint8_t* right = &pixels[(4 * 8 + 6) * 4];
    CHECK(left[0] == 255);
    CHECK(left[1] == 0);
    CHECK(left[3] == 255);
    CHECK(right[3] == 0);
}
