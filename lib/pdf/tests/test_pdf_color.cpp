#include "pr/float.h"
#include "pr/pdf.h"
#include "pr/pdf_document.h"
#include "pr/string.h"

#include "pdf/src/pdf_color.h"
#include "pdf/tests/pdf_document_fixture.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// A document whose page's resources name color spaces in `spaces`, the entries of a ColorSpace dictionary, and whose
// objects from 5 up are `extra`'s.
template <typename Extra>
String withSpaces(PrStringView spaces, Extra extra) {
    String resources("<< /ColorSpace << ");
    resources.append(spaces).append(" >> >>");
    return onePage("", resources, extra);
}

String withSpaces(PrStringView spaces) {
    return withSpaces(spaces, [](Builder&) {});
}

// Reads spaces of a document's page.
struct Spaces {
    Loaded loaded;
    ScopedArena arena;
    PdfColorCache cache{};
    PdfColorContext context{};

    explicit Spaces(PrStringView text) : loaded(text) {
        REQUIRE(loaded.document != nullptr);
        PrPdfPage page = prPdfDocumentPage(loaded.document, 0);
        context = PdfColorContext{loaded.document, page.resources, &arena, &cache};
    }
    ~Spaces() { pdfColorCacheReset(cache); }

    // The space of the name `name`: a family's, or one of the resources'.
    const PdfColorSpace* named(PrStringView name) const {
        return pdfColorSpaceCreate(context, prPdfValueFromName(name));
    }
};

// Converts the components to sRGB.
template <size_t N>
PrColor srgb(const PdfColorSpace& space, const float (&components)[N]) {
    float values[kPdfColorMaxComponents] = {};
    for (size_t i = 0; i < N; ++i)
        values[i] = components[i];
    return pdfColorToSrgb(space, values, PrColorIntent_RelativeColorimetric);
}

// Checks that `color` is (r, g, b) and opaque, to within `epsilon`.
void checkColor(PrColor color, float r, float g, float b, float epsilon = 0.002f) {
    INFO("expected ", r, " ", g, " ", b, " and got ", color.r, " ", color.g, " ", color.b);
    CHECK(prF32Abs(color.r - r) <= epsilon);
    CHECK(prF32Abs(color.g - g) <= epsilon);
    CHECK(prF32Abs(color.b - b) <= epsilon);
    CHECK(color.a == 1);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("pdf color: the device families convert their components, and their initial colors are black") {
    Spaces s(withSpaces(""));
    const PdfColorSpace* gray = s.named("DeviceGray");
    const PdfColorSpace* rgb = s.named("DeviceRGB");
    const PdfColorSpace* cmyk = s.named("DeviceCMYK");
    REQUIRE(gray != nullptr);
    REQUIRE(rgb != nullptr);
    REQUIRE(cmyk != nullptr);
    CHECK(gray->components == 1);
    CHECK(rgb->components == 3);
    CHECK(cmyk->components == 4);
    checkColor(srgb(*gray, {0.5f}), 0.5f, 0.5f, 0.5f);
    checkColor(srgb(*rgb, {1, 0.5f, 0}), 1, 0.5f, 0);
    checkColor(srgb(*cmyk, {0, 1, 1, 0}), 1, 0, 0);
    checkColor(srgb(*cmyk, {0, 0, 0, 1}), 0, 0, 0);

    float initial[4] = {9, 9, 9, 9};
    pdfColorSpaceInitial(*cmyk, initial);
    checkColor(srgb(*cmyk, {initial[0], initial[1], initial[2], initial[3]}), 0, 0, 0);
    pdfColorSpaceInitial(*rgb, initial);
    CHECK(initial[0] == 0);

    // An inline image's abbreviations name the same families.
    CHECK(s.named("G")->family == PdfColorFamily_DeviceGray);
    CHECK(s.named("RGB")->family == PdfColorFamily_DeviceRgb);
    CHECK(s.named("CMYK")->family == PdfColorFamily_DeviceCmyk);
    CHECK(s.named("Unknown") == nullptr);
}

TEST_CASE("pdf color: an Indexed space looks its index up in its table, and decodes images to its whole table") {
    Spaces s(withSpaces("/I1 [/Indexed /DeviceRGB 2 <FF0000 00FF00 0000FF>] /I2 [/I /RGB 0 6 0 R]",
        [](Builder& b) { b.stream(6, "", literal("\x80\x80\x80")); }));
    const PdfColorSpace* indexed = s.named("I1");
    REQUIRE(indexed != nullptr);
    CHECK(indexed->family == PdfColorFamily_Indexed);
    CHECK(indexed->hival == 2);
    checkColor(srgb(*indexed, {1}), 0, 1, 0);
    // An index is rounded and clipped to the table.
    checkColor(srgb(*indexed, {1.6f}), 0, 0, 1);
    checkColor(srgb(*indexed, {7}), 0, 0, 1);
    float decode[2] = {};
    pdfColorSpaceDecode(*indexed, 4, decode);
    CHECK(decode[0] == 0);
    CHECK(decode[1] == 15);

    // The table may be a stream, and the family's name abbreviated as an inline image abbreviates it.
    const PdfColorSpace* streamed = s.named("I2");
    REQUIRE(streamed != nullptr);
    checkColor(srgb(*streamed, {0}), 128.0f / 255, 128.0f / 255, 128.0f / 255);
}

TEST_CASE("pdf color: Separation and DeviceN tint through their functions, and the None colorant paints nothing") {
    Spaces s(withSpaces("/Spot [/Separation /Spot /DeviceRGB 6 0 R] /Gone [/Separation /None /DeviceRGB 6 0 R] "
        "/Two [/DeviceN [/A /None] /DeviceRGB 7 0 R] /Neither [/DeviceN [/None /None] /DeviceRGB 7 0 R] "
        "/All [/Separation /All /DeviceGray 8 0 R]",
        [](Builder& b) {
            b.object(6, "<< /FunctionType 2 /Domain [0 1] /C0 [1 1 1] /C1 [1 0 0] /N 1 >>");
            b.stream(7, "/FunctionType 4 /Domain [0 1 0 1] /Range [0 1 0 1 0 1]", "{ pop dup dup }");
            b.object(8, "<< /FunctionType 2 /Domain [0 1] /C0 [1] /C1 [0] /N 1 >>");
        }));
    const PdfColorSpace* spot = s.named("Spot");
    REQUIRE(spot != nullptr);
    CHECK(spot->components == 1);
    checkColor(srgb(*spot, {0.5f}), 1, 0.5f, 0.5f);
    // The initial tint is full.
    float initial[2] = {};
    pdfColorSpaceInitial(*spot, initial);
    CHECK(initial[0] == 1);

    const PdfColorSpace* gone = s.named("Gone");
    REQUIRE(gone != nullptr);
    CHECK(gone->none);
    CHECK(srgb(*gone, {1}).a == 0);

    const PdfColorSpace* two = s.named("Two");
    REQUIRE(two != nullptr);
    CHECK(two->components == 2);
    CHECK_FALSE(two->none);
    checkColor(srgb(*two, {0.25f, 1}), 0.25f, 0.25f, 0.25f);
    const PdfColorSpace* neither = s.named("Neither");
    REQUIRE(neither != nullptr);
    CHECK(neither->none);

    const PdfColorSpace* all = s.named("All");
    REQUIRE(all != nullptr);
    checkColor(srgb(*all, {1}), 0, 0, 0);
}

TEST_CASE("pdf color: CalGray, CalRGB and Lab convert through XYZ to sRGB") {
    Spaces s(withSpaces("/Gray [/CalGray << /WhitePoint [0.9505 1 1.089] /Gamma 2.2 >>] "
        "/Rgb [/CalRGB << /WhitePoint [0.9505 1 1.089] /Matrix [0.9505 0 0 0 1 0 0 0 1.089] >>] "
        "/Lab [/Lab << /WhitePoint [0.9642 1 0.8249] /Range [-50 50 -50 50] >>] /NoWhite [/CalGray << /Gamma 1 >>]"));
    const PdfColorSpace* gray = s.named("Gray");
    REQUIRE(gray != nullptr);
    checkColor(srgb(*gray, {1}), 1, 1, 1, 0.01f);
    checkColor(srgb(*gray, {0}), 0, 0, 0, 0.01f);
    // A middle gray is lighter in sRGB than its gamma-encoded value, as a gamma of 2.2 is darker than sRGB's curve at
    // the same value only slightly: its luminance is 0.5^2.2.
    PrColor middle = srgb(*gray, {0.5f});
    CHECK(middle.r == doctest::Approx(middle.g).epsilon(0.01));
    CHECK(middle.r > 0.45f);
    CHECK(middle.r < 0.55f);

    // A matrix that takes full components to the white point makes them white.
    const PdfColorSpace* rgb = s.named("Rgb");
    REQUIRE(rgb != nullptr);
    checkColor(srgb(*rgb, {1, 1, 1}), 1, 1, 1, 0.01f);

    const PdfColorSpace* lab = s.named("Lab");
    REQUIRE(lab != nullptr);
    CHECK(lab->components == 3);
    checkColor(srgb(*lab, {100, 0, 0}), 1, 1, 1, 0.01f);
    checkColor(srgb(*lab, {0, 0, 0}), 0, 0, 0, 0.01f);
    // a* and b* are clipped to the range.
    PrColor clipped = srgb(*lab, {50, 90, 0});
    PrColor limit = srgb(*lab, {50, 50, 0});
    CHECK(clipped.r == doctest::Approx(limit.r));
    // The initial color is L* 0, with a* and b* at 0 clipped to the range.
    float initial[3] = {9, 9, 9};
    pdfColorSpaceInitial(*lab, initial);
    CHECK(initial[0] == 0);
    CHECK(initial[1] == 0);
    CHECK(initial[2] == 0);

    // A CIE-based space needs its white point.
    CHECK(s.named("NoWhite") == nullptr);
}

TEST_CASE("pdf color: an ICCBased space whose profile does not parse is its alternate, or the device family of N") {
    Spaces s(withSpaces("/Alt [/ICCBased 6 0 R] /Bare [/ICCBased 7 0 R] /BadN [/ICCBased 8 0 R]", [](Builder& b) {
        b.stream(6, "/N 3 /Alternate /DeviceCMYK", "not a profile");
        b.stream(7, "/N 1", "not a profile");
        b.stream(8, "/N 2", "not a profile");
    }));
    const PdfColorSpace* alternate = s.named("Alt");
    REQUIRE(alternate != nullptr);
    CHECK(alternate->components == 3);
    // An alternate of other components than N is replaced by N's family.
    checkColor(srgb(*alternate, {0, 1, 0}), 0, 1, 0);

    const PdfColorSpace* bare = s.named("Bare");
    REQUIRE(bare != nullptr);
    CHECK(bare->components == 1);
    checkColor(srgb(*bare, {0.25f}), 0.25f, 0.25f, 0.25f);
    // N of no device family is damaged.
    CHECK(s.named("BadN") == nullptr);
}

TEST_CASE("pdf color: a device family's name is the resources' default space for it, if that has its components") {
    Spaces s(withSpaces("/DefaultRGB [/CalRGB << /WhitePoint [0.9505 1 1.089] >>] /DefaultCMYK /DeviceRGB"));
    const PdfColorSpace* rgb = s.named("DeviceRGB");
    REQUIRE(rgb != nullptr);
    CHECK(rgb->family == PdfColorFamily_CalRgb);
    // A default space of other components than its family's is ignored.
    const PdfColorSpace* cmyk = s.named("DeviceCMYK");
    REQUIRE(cmyk != nullptr);
    CHECK(cmyk->family == PdfColorFamily_DeviceCmyk);
    // The device space itself has no default applied.
    CHECK(pdfColorSpaceDevice(s.cache, PdfColorFamily_DeviceRgb)->family == PdfColorFamily_DeviceRgb);
}

TEST_CASE("pdf color: damaged spaces are null, and a space that names itself does not loop") {
    Spaces s(withSpaces("/Loop [/Indexed /Loop 0 <00>] /NoTint [/Separation /Spot /DeviceRGB] "
        "/Short [/Indexed /DeviceRGB 3 <FF0000>] /Empty []"));
    CHECK(s.named("Loop") == nullptr);
    CHECK(s.named("NoTint") == nullptr);
    CHECK(s.named("Empty") == nullptr);
    // A table shorter than its highest index pads with zeros.
    const PdfColorSpace* shortTable = s.named("Short");
    REQUIRE(shortTable != nullptr);
    checkColor(srgb(*shortTable, {0}), 1, 0, 0);
    checkColor(srgb(*shortTable, {3}), 0, 0, 0);
}
