#include "pr/draw_glyph.h"
#include "pr/draw_glyph_backend.h"
#include "pr/font_hinter_backend.h"
#include "pr/string.h"
#include "pr/vec.h"

#include "draw/src/draw_glyph.h"
#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

using namespace pr;

const PrFont* load(const char* name) {
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(openFile(format("{}/{}", PR_FONTS_DIR, name)), 0, nullptr, &font) == PrStatus_Ok);
    return font;
}

// A decoder that records nothing, and counts its calls.
struct CountingDecoder : PrDrawGlyphDecoder {
    uint32_t decoded;
    bool destroyed;
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a glyph is placed by its size, shear, transform and position") {
    const PrFont* font = load("NotoSans[wdth,wght].ttf");
    PrFontGlyph glyph{prFontCodePointGlyph(font, 'H'), {100, 50}};
    PrAffine2 turn = prAffine2Rotate(3.14159265f / 2);
    PrFontDerivation leaning = prFontDerivationDefault();
    leaning.oblique = 0.25f;
    const PrFont* oblique = prFontCreateDerived(font, &leaning);
    PrFontGlyphRun run{};
    run.font = oblique;
    run.size = 20;
    run.glyphs = &glyph;
    run.glyphCount = 1;
    PrAffine2 t = prDrawGlyphTransform(&run, 0);
    // A point one em up the glyph leans a quarter em right.
    PrVec2 up = prAffine2MapPoint(t, PrVec2{0, -1});
    CHECK(up.x == doctest::Approx(105));
    CHECK(up.y == doctest::Approx(30));
    prFontRelease(oblique);
    run.font = font;
    run.transforms = &turn;
    up = prAffine2MapPoint(prDrawGlyphTransform(&run, 0), PrVec2{0, -1});
    CHECK(up.x == doctest::Approx(120));
    CHECK(up.y == doctest::Approx(50).epsilon(1e-4));
    run.transforms = nullptr;
    PrPath* path = prPathCreate();
    CHECK(prDrawGlyphPath(&run, 0, nullptr, path));
    PrRect bounds = prPathBounds(path);
    PrFontMetrics m = prFontMetrics(font);
    CHECK(bounds.bottom == doctest::Approx(50));
    CHECK(bounds.top == doctest::Approx(50 - 20 * m.capHeight));
    // An em of 20 under a scale of 1.5 covers 30 target pixels.
    CHECK(drawGlyphStrike(&run, 0, prAffine2Scale(PrVec2{1.5f, 1.5f})).linear.a == doctest::Approx(30));
    prPathDestroy(path);
    prFontRelease(font);
}

TEST_CASE("an upright glyph lands at the nearest quarter of a target pixel, and any other where its run puts it") {
    const PrFont* font = load("NotoSans[wdth,wght].ttf");
    PrFontGlyph glyph{prFontCodePointGlyph(font, 'H'), {10.3f, 20.9f}};
    PrFontGlyphRun run{};
    run.font = font;
    run.size = 16;
    run.glyphs = &glyph;
    run.glyphCount = 1;
    PrAffine2 identity = prAffine2Identity();
    DrawGlyphStrike strike = drawGlyphStrike(&run, 0, identity);
    CHECK(strike.phased);
    CHECK(strike.linear.a == doctest::Approx(16));
    PrAffine2 landed = drawGlyphLanded(strike, &run, 0, identity);
    PrVec2 origin = drawGlyphOrigin(&run, 0, landed);
    CHECK(origin.x == 10.25f);
    CHECK(origin.y == 21.0f);
    // A mirrored, turned or large glyph is not phased, and lands where its run puts it.
    PrAffine2 transforms[3] = {prAffine2Scale(PrVec2{-1, 1}), prAffine2Rotate(0.5f), identity};
    for (uint32_t i = 0; i < 3; ++i) {
        CAPTURE(i);
        run.size = i == 2 ? kDrawGlyphMaxPhasedEm + 1 : 16;
        strike = drawGlyphStrike(&run, 0, transforms[i]);
        CHECK(!strike.phased);
        landed = drawGlyphLanded(strike, &run, 0, transforms[i]);
        CHECK(prMemEquals(&landed, &transforms[i], sizeof(landed)));
    }
    prFontRelease(font);
}

TEST_CASE("a hinted glyph lands on whole pixels along the axes that its hinting fits") {
    // A hinter that leaves every outline as designed, which the font hints by.
    PrFontHinter hinter{
        .outlineFn = [](PrFontHinter*, const PrFont*, uint16_t, float, PrFontHinting, float, PrPath*) { return false; },
        .advanceFn = [](PrFontHinter*, const PrFont*, uint16_t, float, PrFontHinting, float*) { return false; },
    };
    const PrFont* base = load("NotoSans[wdth,wght].ttf");
    PrFontGlyph glyph{prFontCodePointGlyph(base, 'H'), {10.3f, 20.6f}};
    struct Case {
        PrFontHinting hinting;
        float x;
        float y;
    };
    const Case cases[] = {{PrFontHinting_Full, 10, 21}, {PrFontHinting_Light, 10.25f, 21}};
    for (const Case& c : cases) {
        CAPTURE(int(c.hinting));
        PrFontDerivation derivation = prFontDerivationDefault();
        derivation.overrides = PrFontOverrideFlag_Hinting;
        derivation.hinting = c.hinting;
        derivation.hinter = &hinter;
        const PrFont* font = prFontCreateDerived(base, &derivation);
        PrFontGlyphRun run{.font = font, .size = 16, .glyphs = &glyph, .glyphCount = 1};
        PrAffine2 identity = prAffine2Identity();
        DrawGlyphStrike strike = drawGlyphStrike(&run, 0, identity);
        CHECK(strike.pixelsPerEm == 16);
        PrVec2 origin = drawGlyphOrigin(&run, 0, drawGlyphLanded(strike, &run, 0, identity));
        CHECK(origin.x == c.x);
        CHECK(origin.y == c.y);
        // A glyph that the font does not hint, under a scale that is not plain, lands at a quarter pixel.
        PrAffine2 stretched = prAffine2Scale(PrVec2{1, 1.5f});
        strike = drawGlyphStrike(&run, 0, stretched);
        CHECK(strike.pixelsPerEm == 0);
        origin = drawGlyphOrigin(&run, 0, drawGlyphLanded(strike, &run, 0, stretched));
        CHECK(origin.x == 10.25f);
        CHECK(origin.y == 31);
        prFontRelease(font);
    }
    prFontRelease(base);
}

TEST_CASE("a glyph decoder is called through its functions") {
    CountingDecoder decoder{};
    decoder.destroyFn = [](PrDrawGlyphDecoder* d) { static_cast<CountingDecoder*>(d)->destroyed = true; };
    decoder.decodeFn = [](PrDrawGlyphDecoder* d, const PrFont*, uint16_t glyph, float, const PrFontPalette*, PrColor,
            PrDrawRecorder*) {
        ++static_cast<CountingDecoder*>(d)->decoded;
        return glyph == 7;
    };
    const PrFont* font = load("NotoSans[wdth,wght].ttf");
    PrDrawRecorder* recorder = reinterpret_cast<PrDrawRecorder*>(&decoder);
    CHECK(prDrawGlyphDecoderDecode(&decoder, font, 7, 16, nullptr, PrColor{0, 0, 0, 1}, recorder));
    CHECK(!prDrawGlyphDecoderDecode(&decoder, font, 8, 16, nullptr, PrColor{0, 0, 0, 1}, recorder));
    CHECK(decoder.decoded == 2);
    prDrawGlyphDecoderDestroy(&decoder);
    CHECK(decoder.destroyed);
    prDrawGlyphDecoderDestroy(nullptr);
    prFontRelease(font);
}

TEST_CASE("a set of glyph decoders records a glyph with the first that draws it, and frees them") {
    // The first decoder draws glyph 7, and the second glyphs 7 and 8.
    CountingDecoder first{};
    CountingDecoder second{};
    auto destroy = [](PrDrawGlyphDecoder* d) { static_cast<CountingDecoder*>(d)->destroyed = true; };
    first.destroyFn = destroy;
    second.destroyFn = destroy;
    first.decodeFn = [](PrDrawGlyphDecoder* d, const PrFont*, uint16_t glyph, float, const PrFontPalette*, PrColor,
            PrDrawRecorder*) {
        ++static_cast<CountingDecoder*>(d)->decoded;
        return glyph == 7;
    };
    second.decodeFn = [](PrDrawGlyphDecoder* d, const PrFont*, uint16_t glyph, float, const PrFontPalette*, PrColor,
            PrDrawRecorder*) {
        ++static_cast<CountingDecoder*>(d)->decoded;
        return glyph == 7 || glyph == 8;
    };
    PrDrawGlyphDecoder* decoders[] = {&first, &second};
    PrDrawGlyphDecoderSet* set = prDrawGlyphDecoderSetCreate(decoders, 2);
    const PrFont* font = load("NotoSans[wdth,wght].ttf");
    PrDrawRecorder* recorder = reinterpret_cast<PrDrawRecorder*>(&first);
    const PrColor black{0, 0, 0, 1};
    CHECK(prDrawGlyphDecoderSetDecode(set, font, 7, 16, nullptr, black, recorder));
    CHECK(first.decoded == 1);
    CHECK(second.decoded == 0);
    CHECK(prDrawGlyphDecoderSetDecode(set, font, 8, 16, nullptr, black, recorder));
    CHECK(!prDrawGlyphDecoderSetDecode(set, font, 9, 16, nullptr, black, recorder));
    CHECK(first.decoded == 3);
    CHECK(second.decoded == 2);
    prDrawGlyphDecoderSetDestroy(set);
    CHECK(first.destroyed);
    CHECK(second.destroyed);
    // An empty set draws no glyph.
    PrDrawGlyphDecoderSet* empty = prDrawGlyphDecoderSetCreate(nullptr, 0);
    CHECK(!prDrawGlyphDecoderSetDecode(empty, font, 7, 16, nullptr, black, recorder));
    prDrawGlyphDecoderSetDestroy(empty);
    prDrawGlyphDecoderSetDestroy(nullptr);
    prFontRelease(font);
}
