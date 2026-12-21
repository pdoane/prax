#include "pr/array.h"
#include "pr/kit_box.h"
#include "pr/kit_theme.h"
#include "pr/mem.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "apps/browser/statistics.h"
#include "tools/harness/harness_png.h"
#include "tools/harness/kit_fixture.h"

#include "tools/harness/test.h"

using namespace browser;
using namespace harness;

namespace {

// Figures of a frame of a page at 1280 by 800 px and a pixel ratio of 2, with a second of frames by input and commits.
FrameFigures pageFigures() {
    FrameFigures f{};
    f.handled = 1300;
    f.rendered = 1234;
    f.averages = FrameAverages{.framesPerSecond = 59.9, .cpu = 2.314, .wait = 0, .gpu = 1.2};
    f.causes[FrameCause_Input] = 52;
    f.causes[FrameCause_Commit] = 3;
    f.causes[FrameCause_Statistics] = 1;
    f.skipped = 40;
    f.pixels = 2560 * 1600;
    PrDrawStats& s = f.draw;
    s.devicePasses = 95;
    s.plan.passes = 94;
    s.deviceDraws = 120;
    s.primitives = 1299;
    s.plan.surfaces = 31;
    s.plan.surfacePixels = f.pixels / 10;
    s.plan.surfaceCauses[PrDrawSurfaceCause_Opacity] = {.count = 7, .pixels = f.pixels / 20};
    s.plan.surfaceCauses[PrDrawSurfaceCause_ClipMask] = {.count = 23, .pixels = f.pixels / 20 - 100};
    s.plan.surfaceCauses[PrDrawSurfaceCause_Source] = {.count = 1, .pixels = 100};
    s.plan.keptSurfaces = 8;
    s.keptTexels = f.pixels / 25;
    s.pipelineCount = 3;
    s.pipelines[0] = {.name = "basic", .primitives = 122, .draws = 9, .pixels = 3 * f.pixels};
    s.pipelines[1] = {.name = "general", .primitives = 1177, .draws = 111, .pixels = f.pixels};
    s.pipelines[2] = {.name = "filter", .primitives = 0, .pixels = 0};
    return f;
}

// Returns the labels of a part's rows, joined by commas.
String labelsOf(const StatsPart& part) {
    String labels;
    for (const StatsRow& row : part.rows)
        labels = format("{}{}{}", labels, labels.isEmpty() ? "" : ",", row.label);
    return labels;
}

// Returns the values of the part's row `label`, joined by slashes, or nothing if it has no such row.
String valuesOf(const StatsPart& part, PrStringView label) {
    for (const StatsRow& row : part.rows) {
        if (row.label != label)
            continue;
        String values;
        for (const String& value : row.values)
            values = format("{}{}{}", values, values.isEmpty() ? "" : "/", value);
        return values;
    }
    return String();
}

} // namespace

TEST_CASE("the statistics show the frame, its causes, the surfaces and the pipelines, without rows of zero") {
    Array<StatsPart> parts = statsParts(pageFigures());
    REQUIRE(parts.count() == 4);
    CHECK(parts[0].heading == "Frame");
    // The wait for a drawable, the splits and the fragments are zero, so they have no rows.
    CHECK(labelsOf(parts[0]) == "handled,rendered,frames/s,thread ms,GPU ms,passes,draws,primitives,overdraw");
    CHECK(valuesOf(parts[0], "handled") == "1300");
    CHECK(valuesOf(parts[0], "rendered") == "1234");
    CHECK(valuesOf(parts[0], "frames/s") == "59.9");
    CHECK(valuesOf(parts[0], "thread ms") == "2.31");
    CHECK(valuesOf(parts[0], "overdraw") == "4.00×");
    CHECK(parts[1].heading == "Frames by cause");
    CHECK(labelsOf(parts[1]) == "input,commit,statistics,skipped");
    CHECK(valuesOf(parts[1], "skipped") == "40");
    // A surface's area is a multiple of the viewport, and one too small to show at two places is shown as a bound.
    CHECK(parts[2].heading == "Surfaces");
    CHECK(parts[2].columns.count() == 2);
    CHECK(labelsOf(parts[2]) == "opacity,clip mask,source,total,kept read,kept held");
    CHECK(valuesOf(parts[2], "opacity") == "7/0.05×");
    CHECK(valuesOf(parts[2], "source") == "1/<0.01×");
    CHECK(valuesOf(parts[2], "total") == "31/0.10×");
    // The surfaces that the frame read from those that it keeps, and what it keeps.
    CHECK(valuesOf(parts[2], "kept read") == "8");
    CHECK(valuesOf(parts[2], "kept held") == "0.04×");
    // A pipeline that drew nothing has no row.
    CHECK(parts[3].heading == "Pipelines");
    CHECK(labelsOf(parts[3]) == "basic,general");
    CHECK(parts[3].columns.count() == 3);
    CHECK(valuesOf(parts[3], "basic") == "122/9/75.0%");
}

TEST_CASE("the statistics leave out the parts that have no rows") {
    FrameFigures f{};
    f.handled = 3;
    f.rendered = 3;
    f.averages.framesPerSecond = 1;
    Array<StatsPart> parts = statsParts(f);
    REQUIRE(parts.count() == 1);
    CHECK(labelsOf(parts[0]) == "handled,rendered,frames/s");
}

TEST_CASE("the statistics show the window thread's time handling input, which delays the frames") {
    FrameFigures f{};
    f.averages.events = 21.5;
    f.longestEvent = 48.25;
    Array<StatsPart> parts = statsParts(f);
    REQUIRE(parts.count() == 1);
    CHECK(valuesOf(parts[0], "events ms") == "21.50");
    CHECK(valuesOf(parts[0], "longest event ms") == "48.25");
}

TEST_CASE("the statistics change from one second to the next while frames run that render nothing") {
    FrameFigures before{};
    before.handled = 500;
    before.rendered = 20;
    before.causes[FrameCause_Animation] = 120;
    before.skipped = 120;
    FrameFigures after = before;
    after.handled = 620;
    CHECK(statsLine(statsParts(before)) != statsLine(statsParts(after)));
}

TEST_CASE("the statistics' line names each figure by its part and label") {
    String line = statsLine(statsParts(pageFigures()));
    auto has = [&](PrStringView text) { return prStringFind(line, text) != line.count(); };
    CHECK(prStringFind(line, "frame.handled=1300 frame.rendered=1234 frame.frames/s=59.9 frame.thread-ms=2.31") == 0);
    CHECK(has("frames.input=52 frames.commit=3"));
    CHECK(has("surfaces.clip-mask=23/0.05×"));
    CHECK(has("surfaces.kept-held=0.04× "));
    CHECK(has("pipelines.general=1177/111/25.0%"));
}

TEST_CASE("the statistics panel is opaque and compact over a light page and a dark page") {
    const PrKitThemeVariant variants[] = {PrKitThemeVariant_Light, PrKitThemeVariant_Dark};
    for (PrKitThemeVariant variant : variants) {
        CAPTURE(int(variant));
        KitFixture f;
        PrKitTheme theme = prKitThemeStudio(variant, f.fonts);
        prKitSetTheme(f.kit, &theme);
        f.background = PrKitBackground_None;
        Array<StatsPart> parts = statsParts(pageFigures());
        PrLayoutNode panel = kPrLayoutNodeNone;
        // The panel sits in the top right corner of the page, as the browser places it.
        f.build = [&](PrLayoutNode root) {
            PrKitBoxStyle slot{.align = PrKitAlign_End, .padding = prKitEdgesAll(8), .place = {.flex = PrKitFlex_Fill}};
            panel = statsPanel(f.kit, prKitBox(f.kit, root, {}, slot), parts);
        };
        f.frame();
        f.frame();
        PrRect box = f.bounds(panel);
        CHECK(prRectWidth(box) < 240);
        CHECK(prRectHeight(box) < 460);
        Array<uint8_t> drawn;
        REQUIRE(f.render(&drawn, KitCanvas_Unfilled));
        // The panel over each page, which is white or black, in premultiplied values over opaque pixels.
        const uint8_t pages[] = {255, 0};
        Array<uint8_t> shown[2];
        for (uint32_t p = 0; p < 2; ++p) {
            shown[p] = drawn;
            uint8_t* px = shown[p].data();
            for (uint32_t i = 0; i < shown[p].count(); i += 4) {
                uint32_t under = 255 - px[i + 3];
                for (uint32_t k = 0; k < 3; ++k)
                    px[i + k] = uint8_t(px[i + k] + (pages[p] * under + 127) / 255);
                px[i + 3] = 255;
            }
            const char* scheme = variant == PrKitThemeVariant_Light ? "light" : "dark";
            const char* page = pages[p] == 255 ? "light" : "dark";
            String path = format("{}/statistics_{}_theme_{}_page.png", BROWSER_TESTS_OUTPUT_DIR, scheme, page);
            PrPixelView view{
                shown[p].data(), size_t(KitFixture::kRenderWidth) * 4,
                {KitFixture::kRenderWidth, KitFixture::kRenderHeight},
            };
            Array<char> name(path.count() + 1);
            prMemCopy(name.data(), path.data(), path.count());
            name[path.count()] = 0;
            CHECK(harnessWritePng(name.data(), view));
        }
        // Inside its rules, the panel's pixels are the same over either page.
        uint32_t differing = 0;
        for (int32_t y = int32_t(box.top) + 1; y < int32_t(box.bottom) - 1; ++y) {
            for (int32_t x = int32_t(box.left) + 1; x < int32_t(box.right) - 1; ++x) {
                uint32_t at = (uint32_t(y) * KitFixture::kRenderWidth + uint32_t(x)) * 4;
                for (uint32_t k = 0; k < 3; ++k)
                    differing += shown[0][at + k] != shown[1][at + k] ? 1 : 0;
            }
        }
        CHECK(differing == 0);
    }
}
