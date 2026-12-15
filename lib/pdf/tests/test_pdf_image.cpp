#include "pr/pdf.h"
#include "pr/pdf_document.h"
#include "pr/string.h"

#include "pdf/src/pdf_image.h"
#include "pdf/tests/pdf_document_fixture.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// A document whose object 5 is an image of `dictionary`'s entries and `data`, and whose objects from 6 up are
// `extra`'s.
template <typename Extra>
String withImage(PrStringView dictionary, PrStringView data, Extra extra) {
    return onePage("", "<< >>", [&](Builder& b) {
        String entries("/Type /XObject /Subtype /Image ");
        entries.append(dictionary);
        b.stream(5, entries, data);
        extra(b);
    });
}

String withImage(PrStringView dictionary, PrStringView data) {
    return withImage(dictionary, data, [](Builder&) {});
}

// An image decoded from object 5 of a document.
struct Decoded {
    Loaded loaded;
    ScopedArena arena;
    PdfColorCache cache{};
    PdfImagePixels pixels{};
    bool ok = false;

    explicit Decoded(PrStringView text) : loaded(text) {
        REQUIRE(loaded.document != nullptr);
        PrPdfPage page = prPdfDocumentPage(loaded.document, 0);
        PdfImageContext context{
            .color = PdfColorContext{loaded.document, page.resources, &arena, &cache},
            .codec = nullptr,
            .diagnostics = loaded.diagnostics,
            .intent = PrColorIntent_RelativeColorimetric,
        };
        ok = pdfImageDecode(context, loaded.object(5), PrPdfReference{5, 0}, &pixels);
    }
    ~Decoded() {
        pdfImagePixelsReset(pixels);
        pdfColorCacheReset(cache);
    }

    // The channel `channel` of the pixel at (x, y).
    uint8_t at(uint32_t x, uint32_t y, uint32_t channel) const {
        return pixels.pixels.data[(size_t(y) * pixels.width + x) * 4 + channel];
    }
    // The gray of the pixel at (x, y), its red.
    uint8_t gray(uint32_t x, uint32_t y = 0) const { return at(x, y, 0); }
    uint8_t alpha(uint32_t x, uint32_t y = 0) const { return at(x, y, 3); }
};

// A JPEG 2000 codestream of a 13 × 7 gray image, coded losslessly by OpenJPEG, whose samples are (19x + 31y) mod 256.
constexpr char kJpxGray[] =
    "\xff\x4f\xff\x51\x00\x29\x00\x00\x00\x00\x00\x0d\x00\x00\x00\x07\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x0d"
    "\x00\x00\x00\x07\x00\x00\x00\x00\x00\x00\x00\x00\x00\x01\x07\x01\x01\xff\x52\x00\x0c\x00\x00\x00\x01\x00\x02\x04"
    "\x04\x00\x01\xff\x5c\x00\x0a\x40\x40\x48\x48\x50\x48\x48\x50\xff\x64\x00\x25\x00\x01\x43\x72\x65\x61\x74\x65\x64"
    "\x20\x62\x79\x20\x4f\x70\x65\x6e\x4a\x50\x45\x47\x20\x76\x65\x72\x73\x69\x6f\x6e\x20\x32\x2e\x35\x2e\x34\xff\x90"
    "\x00\x0a\x00\x00\x00\x00\x00\x66\x00\x01\xff\x93\xcf\xb4\x24\x06\x0d\xa3\x5e\xfe\x7e\xa9\xcf\x11\xc7\xda\x0d\x3f"
    "\x00\xb8\xfc\x02\x00\x11\xed\x56\xf3\x58\xd9\x0f\xe8\x6c\x6c\x5c\x54\xb2\x48\xe8\x1f\xbf\x10\x7c\x8e\x5e\xb1\x1e"
    "\x51\xa7\xc7\xda\x19\x3f\x00\xc8\xfc\x02\x40\x19\xac\x34\x2a\x03\xc4\x94\x0a\x94\xfc\x94\x5f\x19\x94\x46\x2a\x08"
    "\xd8\x8d\xd5\xa0\x04\xdf\x7f\x19\x8c\x2d\x84\x23\xc0\x0f\xeb\xbf\xff\xd9";

// A JP2 file of a 4 × 2 gray image with an opacity channel, coded losslessly by OpenJPEG: the gray of each pixel is 60x
// + 20y, and its opacity is 255 in the left half, and 0 and 128 in the rows of the right half.
constexpr char kJpxGrayAlpha[] =
    "\x00\x00\x00\x0c\x6a\x50\x20\x20\x0d\x0a\x87\x0a\x00\x00\x00\x14\x66\x74\x79\x70\x6a\x70\x32\x20\x00\x00\x00\x00"
    "\x6a\x70\x32\x20\x00\x00\x00\x43\x6a\x70\x32\x68\x00\x00\x00\x16\x69\x68\x64\x72\x00\x00\x00\x02\x00\x00\x00\x04"
    "\x00\x02\x07\x07\x00\x00\x00\x00\x00\x0f\x63\x6f\x6c\x72\x01\x00\x00\x00\x00\x00\x11\x00\x00\x00\x16\x63\x64\x65"
    "\x66\x00\x02\x00\x00\x00\x00\x00\x01\x00\x01\x00\x01\x00\x00\x00\x00\x00\x9b\x6a\x70\x32\x63\xff\x4f\xff\x51\x00"
    "\x2c\x00\x00\x00\x00\x00\x04\x00\x00\x00\x02\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x04\x00\x00\x00\x02\x00"
    "\x00\x00\x00\x00\x00\x00\x00\x00\x02\x07\x01\x01\x07\x01\x01\xff\x52\x00\x0c\x00\x00\x00\x01\x00\x00\x04\x04\x00"
    "\x01\xff\x5c\x00\x04\x40\x40\xff\x64\x00\x25\x00\x01\x43\x72\x65\x61\x74\x65\x64\x20\x62\x79\x20\x4f\x70\x65\x6e"
    "\x4a\x50\x45\x47\x20\x76\x65\x72\x73\x69\x6f\x6e\x20\x32\x2e\x35\x2e\x34\xff\x90\x00\x0a\x00\x00\x00\x00\x00\x26"
    "\x00\x01\xff\x93\xdf\x80\x48\x07\xac\x39\x42\xbf\x75\x0f\xbe\x32\xdf\x80\x48\x12\x72\xa0\xf3\x1e\x8d\x4f\x28\xc1"
    "\xff\xd9";

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("pdf image: samples of 1, 2, 4, 8 and 16 bits unpack by row, each row starting at a byte") {
    Decoded one(withImage("/Width 8 /Height 1 /BitsPerComponent 1 /ColorSpace /DeviceGray", literal("\xa5")));
    REQUIRE(one.ok);
    CHECK(one.pixels.width == 8);
    CHECK(one.pixels.opaque);
    const uint8_t expected[8] = {255, 0, 255, 0, 0, 255, 0, 255};
    for (uint32_t x = 0; x < 8; ++x)
        CHECK(one.gray(x) == expected[x]);

    // Two rows of three 2-bit samples: each row is padded to a byte.
    Decoded two(withImage("/Width 3 /Height 2 /BitsPerComponent 2 /ColorSpace /DeviceGray", literal("\x1b\xe4")));
    REQUIRE(two.ok);
    CHECK(two.gray(0, 0) == 0);
    CHECK(two.gray(1, 0) == 85);
    CHECK(two.gray(2, 0) == 170);
    CHECK(two.gray(0, 1) == 255);
    CHECK(two.gray(1, 1) == 170);

    Decoded four(withImage("/Width 2 /Height 1 /BitsPerComponent 4 /ColorSpace /DeviceRGB", literal("\xf0\x0f\x00")));
    REQUIRE(four.ok);
    CHECK(four.at(0, 0, 0) == 255);
    CHECK(four.at(0, 0, 1) == 0);
    CHECK(four.at(0, 0, 2) == 0);
    CHECK(four.at(1, 0, 0) == 255);
    CHECK(four.at(1, 0, 1) == 0);

    Decoded sixteen(withImage("/Width 1 /Height 1 /BitsPerComponent 16 /ColorSpace /DeviceGray", literal("\x80\x00")));
    REQUIRE(sixteen.ok);
    CHECK(sixteen.gray(0) == 128);
}

TEST_CASE("pdf image: a decode array maps samples before their color space, and an Indexed image's to its table") {
    Decoded inverted(withImage("/Width 2 /Height 1 /BitsPerComponent 8 /ColorSpace /DeviceGray /Decode [1 0]",
        literal("\x00\xff")));
    REQUIRE(inverted.ok);
    CHECK(inverted.gray(0) == 255);
    CHECK(inverted.gray(1) == 0);

    Decoded indexed(withImage("/Width 2 /Height 1 /BitsPerComponent 1 /ColorSpace [/Indexed /DeviceRGB 1 <FF0000 0000FF>]",
        literal("\x40")));
    REQUIRE(indexed.ok);
    CHECK(indexed.at(0, 0, 0) == 255);
    CHECK(indexed.at(1, 0, 2) == 255);
    CHECK(indexed.at(1, 0, 0) == 0);
}

TEST_CASE("pdf image: a stencil mask paints where its samples are 0, or 1 with an inverting decode array") {
    Decoded stencil(withImage("/Width 4 /Height 1 /ImageMask true", literal("\x50")));
    REQUIRE(stencil.ok);
    CHECK(stencil.pixels.stencil);
    CHECK(stencil.alpha(0) == 255);
    CHECK(stencil.alpha(1) == 0);
    CHECK(stencil.alpha(2) == 255);
    CHECK(stencil.alpha(3) == 0);

    Decoded inverted(withImage("/Width 4 /Height 1 /ImageMask true /Decode [1 0]", literal("\x50")));
    REQUIRE(inverted.ok);
    CHECK(inverted.alpha(0) == 0);
    CHECK(inverted.alpha(1) == 255);
}

TEST_CASE("pdf image: a color key mask hides the pixels whose samples are all in its ranges") {
    Decoded keyed(withImage("/Width 3 /Height 1 /BitsPerComponent 8 /ColorSpace /DeviceRGB /Mask [0 16 0 0 0 255]",
        literal("\x10\x00\x80\x10\x01\x00\xff\x00\x00")));
    REQUIRE(keyed.ok);
    CHECK_FALSE(keyed.pixels.opaque);
    CHECK(keyed.alpha(0) == 0);
    CHECK(keyed.alpha(1) == 255);
    CHECK(keyed.alpha(2) == 255);
}

TEST_CASE("pdf image: a soft mask gives the alpha, at the finer of its size and the image's, and undoes its matte") {
    Decoded same(withImage("/Width 2 /Height 1 /BitsPerComponent 8 /ColorSpace /DeviceGray /SMask 6 0 R",
        literal("\x40\x40"), [](Builder& b) {
            b.stream(6, "/Type /XObject /Subtype /Image /Width 2 /Height 1 /BitsPerComponent 8 /ColorSpace /DeviceGray",
                literal("\x00\x80"));
        }));
    REQUIRE(same.ok);
    CHECK(same.pixels.width == 2);
    CHECK(same.alpha(0) == 0);
    CHECK(same.alpha(1) == 128);
    CHECK(same.gray(1) == 64);

    // A mask of two by two over an image of one pixel samples the image at the mask's size.
    Decoded finer(withImage("/Width 1 /Height 1 /BitsPerComponent 8 /ColorSpace /DeviceGray /SMask 6 0 R",
        literal("\x40"), [](Builder& b) {
            b.stream(6, "/Type /XObject /Subtype /Image /Width 2 /Height 2 /BitsPerComponent 8 /ColorSpace /DeviceGray",
                literal("\x00\x40\x80\xff"));
        }));
    REQUIRE(finer.ok);
    CHECK(finer.pixels.width == 2);
    CHECK(finer.pixels.height == 2);
    CHECK(finer.alpha(1, 0) == 64);
    CHECK(finer.alpha(1, 1) == 255);
    CHECK(finer.gray(1, 1) == 64);

    // The image's colors were premultiplied over the matte: white here, so that a color c at alpha a is the matte plus
    // (c - matte) / a. 0.75 at alpha 0.5 is 0.5.
    Decoded matte(withImage("/Width 1 /Height 1 /BitsPerComponent 8 /ColorSpace /DeviceGray /SMask 6 0 R",
        literal("\xbf"), [](Builder& b) {
            b.stream(6, "/Type /XObject /Subtype /Image /Width 1 /Height 1 /BitsPerComponent 8 /ColorSpace /DeviceGray "
                "/Matte [1]",
                literal("\x80"));
        }));
    REQUIRE(matte.ok);
    CHECK(matte.alpha(0) == 128);
    CHECK(int(matte.gray(0)) >= 126);
    CHECK(int(matte.gray(0)) <= 129);
}

TEST_CASE("pdf image: short data reads as zeros, and an image without its entries is damaged") {
    Decoded cut(withImage("/Width 4 /Height 1 /BitsPerComponent 8 /ColorSpace /DeviceGray", literal("\xff\xff")));
    REQUIRE(cut.ok);
    CHECK(cut.gray(1) == 255);
    CHECK(cut.gray(2) == 0);
    CHECK(cut.gray(3) == 0);

    Decoded noWidth(withImage("/Height 1 /BitsPerComponent 8 /ColorSpace /DeviceGray", literal("\xff")));
    CHECK_FALSE(noWidth.ok);
    CHECK(noWidth.loaded.count(PrPdfDiagnosticKind_ResourceDamaged) != 0);

    // An image without a color space is read as gray.
    Decoded noSpace(withImage("/Width 1 /Height 1 /BitsPerComponent 8", literal("\xff")));
    REQUIRE(noSpace.ok);
    CHECK(noSpace.gray(0) == 255);
    CHECK(noSpace.loaded.count(PrPdfDiagnosticKind_ResourceDamaged) == 1);

    // A filter that is an image codec's needs the codecs, which this context lacks.
    Decoded jpeg(withImage("/Width 1 /Height 1 /BitsPerComponent 8 /ColorSpace /DeviceGray /Filter /DCTDecode",
        literal("\xff\xd8")));
    CHECK_FALSE(jpeg.ok);
    CHECK(jpeg.loaded.count(PrPdfDiagnosticKind_ResourceUnsupported) != 0);
}

TEST_CASE("pdf image: CCITTFaxDecode decodes by its parameters, 0 bits black unless BlackIs1") {
    // Group 4 data of 16 × 2: a row of 8 black pixels and 8 white, and a white row.
    const char* dictionary = "/Width 16 /Height 2 /BitsPerComponent 1 /ColorSpace /DeviceGray /Filter /CCITTFaxDecode "
        "/DecodeParms << /K -1 /Columns 16 /Rows 2 >>";
    Decoded fax(withImage(dictionary, literal("\x26\xa2\xc6")));
    REQUIRE(fax.ok);
    CHECK(fax.pixels.width == 16);
    CHECK(fax.gray(0) == 0);
    CHECK(fax.gray(7) == 0);
    CHECK(fax.gray(8) == 255);
    CHECK(fax.gray(0, 1) == 255);
    CHECK(fax.loaded.count(PrPdfDiagnosticKind_ResourceUnsupported) == 0);

    Decoded black(withImage("/Width 16 /Height 2 /BitsPerComponent 1 /ColorSpace /DeviceGray /Filter /CCITTFaxDecode "
        "/DecodeParms << /K -1 /Columns 16 /BlackIs1 true >>",
        literal("\x26\xa2\xc6")));
    REQUIRE(black.ok);
    CHECK(black.gray(0) == 255);
    CHECK(black.gray(8) == 0);
}

TEST_CASE("pdf image: JBIG2Decode decodes its page's segments, black as 0 bits") {
    // The segments of a page of 16 × 2, whose generic region codes with MMR a row of 8 black pixels and 8 white, and a
    // white row.
    const char segments[] = "\x00\x00\x00\x00\x30\x00\x01\x00\x00\x00\x13"
        "\x00\x00\x00\x10\x00\x00\x00\x02\x00\x00\x0b\x22\x00\x00\x0b\x22\x00\x00\x00"
        "\x00\x00\x00\x01\x26\x00\x01\x00\x00\x00\x15"
        "\x00\x00\x00\x10\x00\x00\x00\x02\x00\x00\x00\x00\x00\x00\x00\x00\x00\x01\x26\xa2\xc6";
    Decoded jbig2(withImage("/Width 16 /Height 2 /BitsPerComponent 1 /ColorSpace /DeviceGray /Filter /JBIG2Decode",
        literal(segments)));
    REQUIRE(jbig2.ok);
    CHECK(jbig2.gray(0) == 0);
    CHECK(jbig2.gray(7) == 0);
    CHECK(jbig2.gray(8) == 255);
    CHECK(jbig2.gray(0, 1) == 255);
}

TEST_CASE("pdf image: JPXDecode takes the data's color space and opacity, and ignores a decode array") {
    Decoded gray(withImage("/Width 13 /Height 7 /Filter /JPXDecode /Decode [1 0]",
        PrStringView{kJpxGray, sizeof(kJpxGray) - 1}));
    REQUIRE(gray.ok);
    CHECK(gray.pixels.width == 13);
    CHECK(gray.pixels.height == 7);
    CHECK(gray.pixels.opaque);
    bool exact = true;
    for (uint32_t y = 0; y < 7; ++y) {
        for (uint32_t x = 0; x < 13; ++x)
            exact = exact && gray.gray(x, y) == (x * 19 + y * 31) % 256;
    }
    CHECK(exact);
    CHECK(gray.loaded.count(PrPdfDiagnosticKind_ResourceDamaged) == 0);

    // The opacity channel is the soft mask only if SMaskInData asks for it.
    const PrStringView file{kJpxGrayAlpha, sizeof(kJpxGrayAlpha) - 1};
    Decoded opaque(withImage("/Width 4 /Height 2 /Filter /JPXDecode", file));
    REQUIRE(opaque.ok);
    CHECK(opaque.pixels.opaque);
    CHECK(opaque.gray(3, 1) == 200);
    Decoded masked(withImage("/Width 4 /Height 2 /Filter /JPXDecode /SMaskInData 1", file));
    REQUIRE(masked.ok);
    CHECK_FALSE(masked.pixels.opaque);
    CHECK(masked.gray(1, 0) == 60);
    CHECK(masked.alpha(1, 0) == 255);
    CHECK(masked.alpha(2, 0) == 0);
    CHECK(masked.alpha(3, 1) == 128);
}
