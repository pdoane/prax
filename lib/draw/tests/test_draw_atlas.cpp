#include "pr/array.h"
#include "pr/draw_glyph.h"
#include "pr/mem.h"
#include "pr/min_max.h"
#include "pr/path_polyline.h"
#include "pr/path_rasterizer.h"
#include "pr/path_stroke.h"
#include "pr/string.h"

#include "draw/src/draw_atlas.h"
#include "draw/src/draw_glyph.h"
#include "draw/src/draw_lower.h"
#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

using namespace pr;

constexpr DrawAtlasOptions kDefaults{1024, 4, 0.05f};

const PrFont* load(const char* name) {
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(openFile(format("{}/{}", PR_FONTS_DIR, name)), 0, nullptr, &font) == PrStatus_Ok);
    return font;
}

PrFontGlyphRun runOf(const PrFont* font, const PrFontGlyph* glyphs, uint32_t count, float size) {
    PrFontGlyphRun run{};
    run.font = font;
    run.size = size;
    run.glyphs = glyphs;
    run.glyphCount = count;
    return run;
}

// Ends the atlas's plan and returns its pages.
Array<PrDrawPlanPage> end(DrawAtlas* atlas, uint64_t* read = nullptr) {
    Array<PrDrawPlanPage> pages;
    pages.resize(drawAtlasInfo(atlas).pageCount);
    uint64_t mask = drawAtlasEnd(atlas, pages.data());
    if (read != nullptr)
        *read = mask;
    return pages;
}

// Finds glyphs `first` to `first + count` of the run, which has no transforms of its own, as drawAtlasGlyphs does, in
// the run's strike.
uint32_t findGlyphs(DrawAtlas* atlas, const PrFontGlyphRun* run, uint32_t first, uint32_t count, PrAffine2 toTarget,
        const PrDrawStroke* PR_NULLABLE stroke, PrDrawPlanAtlasEntry* out, uint32_t* written) {
    DrawGlyphStrike strike = drawGlyphStrike(run, first, toTarget);
    return drawAtlasGlyphs(atlas, run, first, count, strike, toTarget, stroke, out, written);
}

// Returns the outline of glyph `index` of the run stroked by `stroke`, as drawAtlasGlyphStroke keeps it.
const PrPathPolyline* glyphStroke(DrawAtlas* atlas, const PrFontGlyphRun* run, uint32_t index, PrAffine2 toTarget,
        const PrDrawStroke* stroke) {
    return drawAtlasGlyphStroke(atlas, drawGlyphStrike(run, index, toTarget), run->glyphs[index].id, stroke);
}

// Finds glyph `index` of the run, and writes its entry, or a zero entry if it draws nothing. Returns false if it is not
// drawn from the atlas.
bool glyphOf(DrawAtlas* atlas, const PrFontGlyphRun* run, uint32_t index, PrAffine2 toTarget, PrDrawPlanAtlasEntry* out) {
    *out = PrDrawPlanAtlasEntry{};
    uint32_t written = 0;
    return findGlyphs(atlas, run, index, 1, toTarget, nullptr, out, &written) == 1;
}

// Returns the total coverage of an entry's texels on its page.
double inked(const PrDrawPlanPage& page, const PrDrawPlanAtlasEntry& e) {
    double sum = 0;
    for (uint32_t y = 0; y < e.extent.y; ++y)
        for (uint32_t x = 0; x < e.extent.x; ++x)
            sum += page.texels.data[size_t(e.texel.y + y) * page.texels.stride + e.texel.x + x] / 255.0;
    return sum;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the atlas rasterizes a glyph once for each quarter pixel and places it on the pixel grid") {
    const PrFont* font = load("NotoSans[wdth,wght].ttf");
    DrawAtlas* atlas = drawAtlasCreate(DrawAtlasOptions{256, 2, 0.05f});
    drawAtlasBegin(atlas, 0);
    uint16_t h = prFontCodePointGlyph(font, 'H');
    PrFontGlyph glyphs[3] = {{h, {10, 40}}, {h, {50.02f, 40}}, {h, {90.5f, 40.3f}}};
    PrFontGlyphRun run = runOf(font, glyphs, 3, 24);
    PrDrawPlanAtlasEntry a{};
    PrDrawPlanAtlasEntry b{};
    PrDrawPlanAtlasEntry c{};
    REQUIRE(glyphOf(atlas, &run, 0, prAffine2Identity(), &a));
    REQUIRE(glyphOf(atlas, &run, 1, prAffine2Identity(), &b));
    REQUIRE(glyphOf(atlas, &run, 2, prAffine2Identity(), &c));
    CHECK(a.extent.x > 0);
    CHECK(drawAtlasInfo(atlas).rasterizations == 2);
    // A glyph at the same phase shares texels, and is placed 40 pixels over.
    CHECK(b.texel.x == a.texel.x);
    CHECK(b.texel.y == a.texel.y);
    CHECK(b.origin.x == a.origin.x + 40);
    CHECK(b.origin.y == a.origin.y);
    // A glyph half a pixel over has another phase.
    CHECK((c.texel.x != a.texel.x || c.texel.y != a.texel.y));
    Array<PrDrawPlanPage> pages = end(atlas);
    REQUIRE(pages.count() == 1);
    CHECK(inked(pages[0], c) == doctest::Approx(inked(pages[0], a)).epsilon(0.02));
    // The page's changes are the texels of the two entries.
    CHECK(pages[0].changed.left == 0);
    CHECK(pages[0].changed.top == 0);
    CHECK(pages[0].changed.right >= int32_t(c.texel.x + c.extent.x));
    CHECK(pages[0].changed.bottom >= int32_t(a.texel.y + a.extent.y));
    CHECK(pages[0].changed.bottom <= int32_t(a.extent.y + c.extent.y));

    // A plan that finds only what the atlas holds changes nothing.
    drawAtlasBegin(atlas, 0);
    REQUIRE(glyphOf(atlas, &run, 1, prAffine2Identity(), &b));
    pages = end(atlas);
    CHECK(prIRectIsEmpty(pages[0].changed));

    // A scale applies to the rasterized glyph and to the position where it is placed.
    drawAtlasBegin(atlas, 0);
    PrDrawPlanAtlasEntry scaled{};
    REQUIRE(glyphOf(atlas, &run, 0, prAffine2Scale(PrVec2{2, 2}), &scaled));
    CHECK(scaled.extent.y >= 2 * a.extent.y - 2);
    CHECK(scaled.extent.y <= 2 * a.extent.y + 2);
    CHECK(scaled.origin.y >= 2 * a.origin.y - 2);
    CHECK(scaled.origin.y <= 2 * a.origin.y + 2);

    // Rotated or mirrored glyphs are not drawn from the atlas.
    CHECK_FALSE(glyphOf(atlas, &run, 0, prAffine2Rotate(0.5f), &a));
    CHECK_FALSE(glyphOf(atlas, &run, 0, prAffine2Scale(PrVec2{-1, 1}), &a));

    // A space has an entry of no texels.
    PrFontGlyph space{prFontCodePointGlyph(font, ' '), {0, 40}};
    PrFontGlyphRun spaces = runOf(font, &space, 1, 24);
    REQUIRE(glyphOf(atlas, &spaces, 0, prAffine2Identity(), &a));
    CHECK(a.extent.x == 0);
    end(atlas);
    drawAtlasDestroy(atlas);
    prFontRelease(font);
}

TEST_CASE("the atlas finds a run's glyphs where drawGlyphLanded draws them, and stops at one it does not hold") {
    const PrFont* font = load("NotoSans[wdth,wght].ttf");
    DrawAtlas* atlas = drawAtlasCreate(kDefaults);
    drawAtlasBegin(atlas, 0);
    const char* text = "A run, of glyphs";
    PrFontGlyph glyphs[16];
    for (uint32_t i = 0; i < 16; ++i)
        glyphs[i] = PrFontGlyph{prFontCodePointGlyph(font, uint32_t(text[i])), {3.1f + 7.37f * float(i), 20.6f}};
    PrFontGlyphRun run = runOf(font, glyphs, 16, 13);
    PrAffine2 toTarget = prAffine2Concat(prAffine2Scale(PrVec2{1.25f, 1.25f}), prAffine2Translate(PrVec2{0.4f, 9.9f}));
    PrDrawPlanAtlasEntry entries[16]{};
    uint32_t written = 0;
    REQUIRE(findGlyphs(atlas, &run, 0, 16, toTarget, nullptr, entries, &written) == 16);
    // The three spaces have no entries.
    REQUIRE(written == 13);
    uint32_t at = 0;
    for (uint32_t i = 0; i < 16; ++i) {
        PrDrawPlanAtlasEntry alone{};
        REQUIRE(glyphOf(atlas, &run, i, toTarget, &alone));
        if (alone.extent.x == 0)
            continue;
        CHECK(prMemEquals(&alone, &entries[at++], sizeof(alone)));
    }
    end(atlas);

    // A glyph that fits on no page stops the run, and the caller goes on after it.
    DrawAtlas* small = drawAtlasCreate(DrawAtlasOptions{24, 1, 0.05f});
    drawAtlasBegin(small, 0);
    PrFontGlyph sized[3] = {glyphs[2], {prFontCodePointGlyph(font, 'W'), {20, 40}}, glyphs[3]};
    PrFontGlyphRun mixed = runOf(font, sized, 3, 13);
    REQUIRE(findGlyphs(small, &mixed, 0, 3, prAffine2Scale(PrVec2{2, 2}), nullptr, entries, &written) == 1);
    CHECK(written == 1);
    CHECK(findGlyphs(small, &mixed, 2, 1, prAffine2Scale(PrVec2{2, 2}), nullptr, entries, &written) == 1);
    CHECK(written == 1);
    // A rotated run is not drawn from the atlas.
    CHECK(findGlyphs(small, &mixed, 0, 3, prAffine2Rotate(0.5f), nullptr, entries, &written) == 0);
    CHECK(written == 0);
    end(small);
    drawAtlasDestroy(small);
    drawAtlasDestroy(atlas);
    prFontRelease(font);
}

TEST_CASE("an atlas glyph's coverage is the coverage of its outline drawn at its phase") {
    const PrFont* font = load("NotoSans[wdth,wght].ttf");
    DrawAtlas* atlas = drawAtlasCreate(kDefaults);
    drawAtlasBegin(atlas, 0);
    PrFontGlyph glyph{prFontCodePointGlyph(font, 'g'), {13.3f, 27.6f}};
    PrFontGlyphRun run = runOf(font, &glyph, 1, 17);
    PrAffine2 toTarget = prAffine2Concat(prAffine2Scale(PrVec2{1.5f, 1.5f}), prAffine2Translate(PrVec2{100.1f, 7}));
    PrDrawPlanAtlasEntry e{};
    REQUIRE(glyphOf(atlas, &run, 0, toTarget, &e));
    Array<PrDrawPlanPage> pages = end(atlas);

    // The uncached fill: the glyph's outline, moved to where drawGlyphLanded draws its origin.
    PrAffine2 drawn = drawGlyphLanded(drawGlyphStrike(&run, 0, toTarget), &run, 0, toTarget);
    PrPath* path = prPathCreate();
    REQUIRE(prDrawGlyphPath(&run, 0, &drawn, path));
    PrPathPolyline outline{};
    prPathFlatten(path, drawn, kDefaults.tolerance, PrPathFlattening_Balanced, &outline);
    Array<uint8_t> mask;
    mask.resize(e.extent.x * e.extent.y);
    PrPathRasterizer* rasterizer = prPathRasterizerCreate();
    prPathRasterizerFill(rasterizer, &outline, PrPathFillRule_NonZero, PrPathCoverage_Area, e.origin,
        PrPixels{mask.data(), e.extent.x, e.extent});
    uint32_t differing = 0;
    for (uint32_t y = 0; y < e.extent.y; ++y) {
        for (uint32_t x = 0; x < e.extent.x; ++x) {
            uint8_t texel = pages[0].texels.data[size_t(e.texel.y + y) * pages[0].texels.stride + e.texel.x + x];
            differing += texel != mask[y * e.extent.x + x] ? 1 : 0;
        }
    }
    CHECK(differing == 0);
    prPathRasterizerDestroy(rasterizer);
    prPathPolylineReset(&outline);
    prPathDestroy(path);
    drawAtlasDestroy(atlas);
    prFontRelease(font);
}

TEST_CASE("an atlas glyph's stroked coverage is the coverage of its stroke's outline drawn at its phase") {
    const PrFont* font = load("NotoSans[wdth,wght].ttf");
    DrawAtlas* atlas = drawAtlasCreate(kDefaults);
    drawAtlasBegin(atlas, 0);
    PrFontGlyph glyph{prFontCodePointGlyph(font, 'g'), {13.3f, 27.6f}};
    PrFontGlyphRun run = runOf(font, &glyph, 1, 17);
    PrAffine2 toTarget = prAffine2Concat(prAffine2Scale(PrVec2{1.5f, 1.5f}), prAffine2Translate(PrVec2{100.1f, 7}));
    const PrDrawStrokeAlign aligns[3] = {PrDrawStrokeAlign_Center, PrDrawStrokeAlign_Inside, PrDrawStrokeAlign_Outside};
    PrDrawPlanAtlasEntry filled{};
    REQUIRE(glyphOf(atlas, &run, 0, toTarget, &filled));
    PrDrawPlanAtlasEntry entries[3]{};
    PrDrawStroke strokes[3]{};
    for (uint32_t i = 0; i < 3; ++i) {
        strokes[i] = PrDrawStroke{.shape = prPathStrokeDefault(), .align = aligns[i]};
        strokes[i].shape.width = 1.5f;
        uint32_t written = 0;
        REQUIRE(findGlyphs(atlas, &run, 0, 1, toTarget, &strokes[i], &entries[i], &written) == 1);
        REQUIRE(written == 1);
    }
    // Each alignment, and the fill, is an entry of its own; a glyph found again is not rasterized again.
    CHECK(drawAtlasInfo(atlas).rasterizations == 4);
    PrDrawPlanAtlasEntry again{};
    uint32_t written = 0;
    REQUIRE(findGlyphs(atlas, &run, 0, 1, toTarget, &strokes[2], &again, &written) == 1);
    CHECK(prMemEquals(&again, &entries[2], sizeof(again)));
    CHECK(drawAtlasInfo(atlas).rasterizations == 4);
    Array<PrDrawPlanPage> pages = end(atlas);

    // The uncached stroke: the stroke of the glyph's outline, moved to where drawGlyphLanded draws its origin.
    PrAffine2 drawn = drawGlyphLanded(drawGlyphStrike(&run, 0, toTarget), &run, 0, toTarget);
    PrPath* path = prPathCreate();
    REQUIRE(prDrawGlyphPath(&run, 0, &drawn, path));
    PrPathRasterizer* rasterizer = prPathRasterizerCreate();
    for (uint32_t i = 0; i < 3; ++i) {
        CAPTURE(i);
        const PrDrawPlanAtlasEntry& e = entries[i];
        PrPathPolyline outline{};
        drawStrokeLower(path, &strokes[i], drawn, kDefaults.tolerance, &outline);
        Array<uint8_t> mask;
        mask.resize(e.extent.x * e.extent.y);
        prPathRasterizerFill(rasterizer, &outline, PrPathFillRule_NonZero, PrPathCoverage_Area, e.origin,
            PrPixels{mask.data(), e.extent.x, e.extent});
        // The stroke lowered at the glyph's own origin differs from it lowered in place by rounding alone.
        int32_t largest = 0;
        for (uint32_t y = 0; y < e.extent.y; ++y) {
            for (uint32_t x = 0; x < e.extent.x; ++x) {
                int32_t texel = pages[0].texels.data[size_t(e.texel.y + y) * pages[0].texels.stride + e.texel.x + x];
                int32_t difference = texel - int32_t(mask[y * e.extent.x + x]);
                largest = max(largest, difference < 0 ? -difference : difference);
            }
        }
        CHECK(largest <= 2);
        prPathPolylineReset(&outline);
    }
    prPathRasterizerDestroy(rasterizer);
    prPathDestroy(path);
    drawAtlasDestroy(atlas);
    prFontRelease(font);
}

TEST_CASE("the atlas keeps a stroked outline of a glyph or path that it does not hold from plan to plan") {
    const PrFont* font = load("NotoSans[wdth,wght].ttf");
    DrawAtlas* atlas = drawAtlasCreate(kDefaults);
    PrDrawStroke stroke{.shape = prPathStrokeDefault(), .align = PrDrawStrokeAlign_Outside};
    stroke.shape.width = 4;
    PrFontGlyph glyphs[2] = {{prFontCodePointGlyph(font, 'O'), {10, 200}}, {prFontCodePointGlyph(font, 'O'), {300, 90}}};
    PrFontGlyphRun run = runOf(font, glyphs, 2, 200);
    PrAffine2 toTarget = prAffine2Concat(prAffine2Scale(PrVec2{2, 2}), prAffine2Translate(PrVec2{3.3f, 7}));

    // A glyph's outline is the same wherever the glyph lies, from its origin.
    drawAtlasBegin(atlas, 0);
    const PrPathPolyline* first = glyphStroke(atlas, &run, 0, toTarget, &stroke);
    REQUIRE(first->pointCount != 0);
    PrPathPolyline kept{};
    prPathPolylineAddPolyline(&kept, first, prAffine2Identity());
    const PrPathPolyline* second = glyphStroke(atlas, &run, 1, toTarget, &stroke);
    CHECK(second == first);
    PrPath* path = prPathCreate();
    PrAffine2 glyph = prAffine2Concat(prDrawGlyphTransform(&run, 0), toTarget);
    REQUIRE(prDrawGlyphPath(&run, 0, &toTarget, path));
    PrPathPolyline lowered{};
    drawStrokeLower(path, &stroke, toTarget, kDefaults.tolerance, &lowered);
    PrRect expected = prPathPolylineBounds(&lowered);
    PrRect placed = prRectOffset(prPathPolylineBounds(first), PrVec2{glyph.e, glyph.f});
    CHECK(placed.left == doctest::Approx(expected.left).epsilon(1e-4));
    CHECK(placed.top == doctest::Approx(expected.top).epsilon(1e-4));
    CHECK(placed.right == doctest::Approx(expected.right).epsilon(1e-4));
    CHECK(placed.bottom == doctest::Approx(expected.bottom).epsilon(1e-4));
    end(atlas);

    // A later plan finds it as it was lowered.
    drawAtlasBegin(atlas, 0);
    const PrPathPolyline* again = glyphStroke(atlas, &run, 0, toTarget, &stroke);
    REQUIRE(again->pointCount == kept.pointCount);
    CHECK(prMemEquals(again->points, kept.points, sizeof(PrVec2) * kept.pointCount));
    end(atlas);

    // A path's outline is kept by the path's id, from the transform's translation.
    drawAtlasBegin(atlas, 0);
    const PrPathPolyline* stroked = drawAtlasPathStroke(atlas, path, toTarget, &stroke);
    PrPathPolyline whole{};
    drawStrokeLower(path, &stroke, prAffine2Concat(toTarget, prAffine2Translate(PrVec2{-toTarget.e, -toTarget.f})),
        kDefaults.tolerance, &whole);
    REQUIRE(stroked->pointCount == whole.pointCount);
    CHECK(prMemEquals(stroked->points, whole.points, sizeof(PrVec2) * whole.pointCount));
    PrAffine2 moved = toTarget;
    moved.e += 100;
    CHECK(drawAtlasPathStroke(atlas, path, moved, &stroke) == stroked);
    end(atlas);
    prPathPolylineReset(&whole);
    prPathPolylineReset(&lowered);
    prPathPolylineReset(&kept);
    prPathDestroy(path);
    drawAtlasDestroy(atlas);
    prFontRelease(font);
}

TEST_CASE("a glyph's own translation moves its atlas entry, which glyphs of one strike share") {
    const PrFont* font = load("NotoSans[wdth,wght].ttf");
    DrawAtlas* atlas = drawAtlasCreate(kDefaults);
    drawAtlasBegin(atlas, 0);
    uint16_t h = prFontCodePointGlyph(font, 'H');
    PrFontGlyph glyphs[2] = {{h, {10, 40}}, {h, {10, 40}}};
    PrAffine2 transforms[2] = {prAffine2Identity(), prAffine2Translate(PrVec2{0, -5})};
    PrFontGlyphRun run = runOf(font, glyphs, 2, 24);
    run.transforms = transforms;
    PrDrawPlanAtlasEntry plain{};
    PrDrawPlanAtlasEntry raised{};
    REQUIRE(glyphOf(atlas, &run, 0, prAffine2Scale(PrVec2{2, 2}), &plain));
    REQUIRE(glyphOf(atlas, &run, 1, prAffine2Scale(PrVec2{2, 2}), &raised));
    CHECK(drawAtlasInfo(atlas).rasterizations == 1);
    CHECK(raised.origin.x == plain.origin.x);
    CHECK(raised.origin.y == plain.origin.y - 10);
    end(atlas);
    drawAtlasDestroy(atlas);
    prFontRelease(font);
}

TEST_CASE("the atlas empties a page that no glyph was found on in this plan when it is full") {
    const PrFont* font = load("NotoSans[wdth,wght].ttf");
    DrawAtlas* atlas = drawAtlasCreate(DrawAtlasOptions{64, 1, 0.05f});
    PrFontGlyph glyphs[2] = {{prFontCodePointGlyph(font, 'W'), {0, 50}}, {prFontCodePointGlyph(font, 'M'), {0, 50}}};
    PrFontGlyphRun run = runOf(font, glyphs, 2, 56);
    PrDrawPlanAtlasEntry g{};
    drawAtlasBegin(atlas, 0);
    REQUIRE(glyphOf(atlas, &run, 0, prAffine2Identity(), &g));
    // The only page has no room beside the first glyph, and this plan reads that page.
    CHECK_FALSE(glyphOf(atlas, &run, 1, prAffine2Identity(), &g));
    uint32_t id = end(atlas)[0].id;
    drawAtlasBegin(atlas, 0);
    REQUIRE(glyphOf(atlas, &run, 1, prAffine2Identity(), &g));
    CHECK(g.texel.x == 0);
    CHECK(drawAtlasInfo(atlas).clears == 1);
    // The first glyph's entry went with its page, and its glyph is rasterized again when it is found.
    CHECK(drawAtlasInfo(atlas).entryCount == 1);
    // The emptied page is the same page.
    CHECK(end(atlas)[0].id == id);
    drawAtlasBegin(atlas, 0);
    REQUIRE(glyphOf(atlas, &run, 0, prAffine2Identity(), &g));
    CHECK(drawAtlasInfo(atlas).rasterizations == 3);
    CHECK(drawAtlasInfo(atlas).entryCount == 1);
    end(atlas);
    drawAtlasDestroy(atlas);
    prFontRelease(font);
}

TEST_CASE("the atlas rasterizes a path's coverage once for each fill, stroke, scale and quarter pixel") {
    DrawAtlas* atlas = drawAtlasCreate(kDefaults);
    drawAtlasBegin(atlas, 0);
    PrPath* path = prPathCreate();
    prPathMoveTo(path, PrVec2{4, 4});
    prPathLineTo(path, PrVec2{20, 12});
    prPathLineTo(path, PrVec2{4, 20});
    PrDrawStroke stroke = prDrawStrokeDefault();
    stroke.shape.width = 2;
    stroke.shape.join = PrPathJoin_Round;
    stroke.shape.startCap = stroke.shape.endCap = PrPathCap_Round;
    PrAffine2 at = prAffine2Concat(prAffine2Scale(PrVec2{0.75f, 0.75f}), prAffine2Translate(PrVec2{10, 30}));

    PrDrawPlanAtlasEntry a{};
    REQUIRE(drawAtlasPath(atlas, path, PrPathFillRule_NonZero, &stroke, at, &a));
    CHECK(a.extent.x > 0);
    CHECK(drawAtlasInfo(atlas).rasterizations == 1);
    // A clone shares the path's id, and a different position on the pixel grid shares its texels.
    PrPath* clone = prPathClone(path);
    PrDrawPlanAtlasEntry b{};
    PrAffine2 over = at;
    over.e += 40;
    REQUIRE(drawAtlasPath(atlas, clone, PrPathFillRule_NonZero, &stroke, over, &b));
    CHECK(drawAtlasInfo(atlas).rasterizations == 1);
    CHECK(b.texel.x == a.texel.x);
    CHECK(b.texel.y == a.texel.y);
    CHECK(b.origin.x == a.origin.x + 40);
    CHECK(b.origin.y == a.origin.y);

    // A different width, phase or scale, or a fill, makes a different entry.
    PrDrawStroke wide = stroke;
    wide.shape.width = 3;
    PrAffine2 half = at;
    half.e += 0.5f;
    PrAffine2 larger = prAffine2Concat(prAffine2Scale(PrVec2{1, 1}), prAffine2Translate(PrVec2{10, 30}));
    PrDrawPlanAtlasEntry wider{};
    PrDrawPlanAtlasEntry halfOver{};
    PrDrawPlanAtlasEntry c{};
    REQUIRE(drawAtlasPath(atlas, path, PrPathFillRule_NonZero, &wide, at, &wider));
    CHECK(drawAtlasInfo(atlas).rasterizations == 2);
    REQUIRE(drawAtlasPath(atlas, path, PrPathFillRule_NonZero, &stroke, half, &halfOver));
    CHECK(drawAtlasInfo(atlas).rasterizations == 3);
    REQUIRE(drawAtlasPath(atlas, path, PrPathFillRule_NonZero, &stroke, larger, &c));
    CHECK(drawAtlasInfo(atlas).rasterizations == 4);
    REQUIRE(drawAtlasPath(atlas, path, PrPathFillRule_NonZero, nullptr, at, &c));
    CHECK(drawAtlasInfo(atlas).rasterizations == 5);
    REQUIRE(drawAtlasPath(atlas, path, PrPathFillRule_EvenOdd, nullptr, at, &c));
    CHECK(drawAtlasInfo(atlas).rasterizations == 6);
    CHECK(drawAtlasInfo(atlas).entryCount == 6);

    // A change to the path gives it a new id, and so a new entry.
    prPathLineTo(clone, PrVec2{12, 4});
    CHECK(prPathId(clone) != prPathId(path));
    REQUIRE(drawAtlasPath(atlas, clone, PrPathFillRule_NonZero, &stroke, at, &c));
    CHECK(drawAtlasInfo(atlas).rasterizations == 7);

    // Rotated, mirrored or large paths are not drawn from the atlas.
    CHECK_FALSE(drawAtlasPath(atlas, path, PrPathFillRule_NonZero, &stroke, prAffine2Rotate(0.5f), &c));
    CHECK_FALSE(drawAtlasPath(atlas, path, PrPathFillRule_NonZero, &stroke, prAffine2Scale(PrVec2{-1, 1}), &c));
    CHECK_FALSE(drawAtlasPath(atlas, path, PrPathFillRule_NonZero, &stroke, prAffine2Scale(PrVec2{10, 10}), &c));
    CHECK(drawAtlasInfo(atlas).rasterizations == 7);

    Array<PrDrawPlanPage> pages = end(atlas);
    CHECK(inked(pages[0], wider) > inked(pages[0], a));
    CHECK(inked(pages[0], halfOver) == doctest::Approx(inked(pages[0], a)).epsilon(0.02));
    prPathDestroy(clone);
    prPathDestroy(path);
    drawAtlasDestroy(atlas);
}

TEST_CASE("the atlas keeps the paths found in this plan and empties pages of others when it is full") {
    DrawAtlas* atlas = drawAtlasCreate(DrawAtlasOptions{64, 1, 0.05f});
    PrPath* square = prPathCreate();
    prPathAddRect(square, PrRect{0, 0, 40, 40});
    PrPath* other = prPathClone(square);
    prPathTransform(other, prAffine2Translate(PrVec2{1, 0}));
    PrDrawPlanAtlasEntry e{};
    drawAtlasBegin(atlas, 0);
    REQUIRE(drawAtlasPath(atlas, square, PrPathFillRule_NonZero, nullptr, prAffine2Identity(), &e));
    CHECK_FALSE(drawAtlasPath(atlas, other, PrPathFillRule_NonZero, nullptr, prAffine2Identity(), &e));
    end(atlas);
    // The square is found again in the next plan, so it keeps its page.
    drawAtlasBegin(atlas, 0);
    REQUIRE(drawAtlasPath(atlas, square, PrPathFillRule_NonZero, nullptr, prAffine2Identity(), &e));
    CHECK_FALSE(drawAtlasPath(atlas, other, PrPathFillRule_NonZero, nullptr, prAffine2Identity(), &e));
    CHECK(drawAtlasInfo(atlas).rasterizations == 1);
    end(atlas);
    // A page that the caller keeps for another plan is not emptied either.
    drawAtlasBegin(atlas, 1);
    CHECK_FALSE(drawAtlasPath(atlas, other, PrPathFillRule_NonZero, nullptr, prAffine2Identity(), &e));
    end(atlas);
    // When the square is not found, it gives up its page.
    drawAtlasBegin(atlas, 0);
    REQUIRE(drawAtlasPath(atlas, other, PrPathFillRule_NonZero, nullptr, prAffine2Identity(), &e));
    CHECK(drawAtlasInfo(atlas).entryCount == 1);
    end(atlas);
    prPathDestroy(other);
    prPathDestroy(square);
    drawAtlasDestroy(atlas);
}

TEST_CASE("a reused segment keeps its pages until one of them is emptied") {
    DrawAtlas* atlas = drawAtlasCreate(DrawAtlasOptions{64, 2, 0.05f});
    PrPath* square = prPathCreate();
    prPathAddRect(square, PrRect{0, 0, 40, 40});
    PrPath* other = prPathClone(square);
    prPathTransform(other, prAffine2Translate(PrVec2{1, 0}));
    PrPath* third = prPathClone(square);
    prPathTransform(third, prAffine2Translate(PrVec2{2, 0}));

    // A segment draws the square, on page 0.
    PrDrawPlanAtlasEntry e{};
    drawAtlasBegin(atlas, 0);
    REQUIRE(drawAtlasPath(atlas, square, PrPathFillRule_NonZero, nullptr, prAffine2Identity(), &e));
    uint64_t pages = uint64_t(1) << e.page;
    uint64_t stamp = drawAtlasStamp(atlas);
    uint64_t read = 0;
    end(atlas, &read);
    CHECK(read == pages);

    // Reused, it keeps page 0, so another path takes a new page, and the plan reads both.
    drawAtlasBegin(atlas, 0);
    CHECK(drawAtlasKeep(atlas, pages, stamp));
    REQUIRE(drawAtlasPath(atlas, other, PrPathFillRule_NonZero, nullptr, prAffine2Identity(), &e));
    CHECK(e.page == 1);
    end(atlas, &read);
    CHECK(read == 3);

    // Not reused, its page is emptied for a third path, and a later reuse finds that out.
    drawAtlasBegin(atlas, 0);
    REQUIRE(drawAtlasPath(atlas, other, PrPathFillRule_NonZero, nullptr, prAffine2Identity(), &e));
    REQUIRE(drawAtlasPath(atlas, third, PrPathFillRule_NonZero, nullptr, prAffine2Identity(), &e));
    CHECK(e.page == 0);
    end(atlas);
    drawAtlasBegin(atlas, 0);
    CHECK_FALSE(drawAtlasKeep(atlas, pages, stamp));
    // A segment planned after the page was emptied keeps it.
    CHECK(drawAtlasKeep(atlas, pages, drawAtlasStamp(atlas)));
    end(atlas);
    prPathDestroy(third);
    prPathDestroy(other);
    prPathDestroy(square);
    drawAtlasDestroy(atlas);
}
