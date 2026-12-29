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
    s.images.inPlace = 30;
    s.images.extracted = 2;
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
        for (uint32_t i = 0; i < row.values.count(); ++i)
            values = format("{}{}{}", values, i == 0 ? "" : "/", row.values[i]);
        return values;
    }
    return String();
}

// Returns the part with `heading`, which the parts must have.
const StatsPart& partOf(const Array<StatsPart>& parts, PrStringView heading) {
    for (const StatsPart& part : parts) {
        if (part.heading == heading)
            return part;
    }
    REQUIRE(false);
    return parts[0];
}

} // namespace

TEST_CASE("the statistics show the time on each side, then what the frames hold, in rows that keep their places") {
    Array<StatsPart> parts = statsParts(pageFigures());
    REQUIRE(parts.count() == 6);
    CHECK(parts[0].heading == "Frame time");
    CHECK(parts[1].heading == "GPU");
    CHECK(parts[2].heading == "Frames");
    CHECK(parts[3].heading == "Draw");
    CHECK(parts[4].heading == "Images");
    CHECK(parts[5].heading == "Pipelines");
    CHECK(parts[0].side == StatsSide_Time);
    CHECK(parts[1].side == StatsSide_Time);
    CHECK(parts[2].side == StatsSide_Content);
    CHECK(parts[4].side == StatsSide_Time);
    // The fixed parts have every row, with no value where nothing was measured.
    CHECK(labelsOf(parts[0]) == "thread,wait,submit,GPU,skipped frame,event");
    CHECK(valuesOf(parts[0], "thread") == "2.31/");
    CHECK(valuesOf(parts[0], "wait") == "/");
    CHECK(labelsOf(parts[2]) ==
        "per second,rendered,handled,skipped,input,commit,scroll,animation,image,chrome,tab,window,statistics,other");
    CHECK(valuesOf(parts[2], "per second") == "59.9");
    CHECK(valuesOf(parts[2], "input") == "52");
    CHECK(valuesOf(parts[2], "scroll") == "");
    CHECK(labelsOf(parts[3]) == "passes,splits,draws,primitives,overdraw,fragments taken,fragments planned,kept read,"
        "kept drawn,kept held,surface MiB");
    CHECK(valuesOf(parts[3], "overdraw") == "4.00×");
    CHECK(valuesOf(parts[3], "kept read") == "8");
    CHECK(valuesOf(parts[3], "kept held") == "0.04×");
    // The images read in place, and those read through a copy by its reason.
    CHECK(labelsOf(parts[4]) == "in place,extracted,limited,premultiplied,resolved");
    CHECK(valuesOf(parts[4], "in place") == "30");
    CHECK(valuesOf(parts[4], "extracted") == "2");
    CHECK(valuesOf(parts[4], "limited") == "");
    // A pipeline that drew nothing has no row.
    CHECK(labelsOf(parts[5]) == "basic,general");
    CHECK(valuesOf(parts[5], "basic") == "122/9/75.0%");
}

TEST_CASE("the statistics show the GPU's time by what it drew, with the surfaces of each, and the target's as the rest") {
    FrameFigures f = pageFigures();
    f.timed = 60;
    f.averages.prepare.data = 0.05;
    f.averages.prepare.surfaces[PrDrawSurfaceCause_Opacity] = 0.25;
    f.averages.prepare.surfaces[PrDrawSurfaceCause_ClipMask] = 0.1;
    f.averages.prepare.surfaces[PrDrawSurfaceCause_Source] = 0.0625;
    Array<StatsPart> parts = statsParts(f);
    const StatsPart& gpu = partOf(parts, "GPU");
    CHECK(gpu.columns.count() == 3);
    CHECK(labelsOf(gpu) == "data,backdrop,filter,layers,masks,other surfaces,target,total");
    CHECK(valuesOf(gpu, "data") == "0.05//");
    CHECK(valuesOf(gpu, "backdrop") == "//");
    // A surface's area is a multiple of the viewport, and one too small to show at two places is shown as a bound.
    CHECK(valuesOf(gpu, "layers") == "0.25/7/0.05×");
    CHECK(valuesOf(gpu, "masks") == "0.10/23/0.05×");
    CHECK(valuesOf(gpu, "other surfaces") == "0.06/1/<0.01×");
    // The target is the frame's GPU time less the prepare's: 1.2 - 0.4625.
    CHECK(valuesOf(gpu, "target") == "0.74//");
    CHECK(valuesOf(gpu, "total") == "1.20/31/0.10×");

    // Without timed prepares, only the total has a time.
    f.timed = 0;
    Array<StatsPart> untimedParts = statsParts(f);
    const StatsPart& untimed = partOf(untimedParts, "GPU");
    CHECK(valuesOf(untimed, "layers") == "/7/0.05×");
    CHECK(valuesOf(untimed, "target") == "//");
    CHECK(valuesOf(untimed, "total") == "1.20/31/0.10×");
}

TEST_CASE("the statistics leave out the parts that depend on what ran when nothing did") {
    FrameFigures f{};
    f.handled = 3;
    f.rendered = 3;
    f.averages.framesPerSecond = 1;
    Array<StatsPart> parts = statsParts(f);
    REQUIRE(parts.count() == 5);
    CHECK(parts[3].heading == "Draw");
    CHECK(parts[4].heading == "Images");
}

TEST_CASE("the statistics show the window thread's time handling input, which delays the frames") {
    FrameFigures f{};
    f.averages.events = 21.5;
    f.longestEvent = 48.25;
    Array<StatsPart> parts = statsParts(f);
    CHECK(valuesOf(parts[0], "event") == "21.50/48.25");
}

TEST_CASE("the statistics split a rendered frame's time on the window's thread into its work and its waits") {
    FrameFigures f{};
    f.averages = FrameAverages{.cpu = 1.25, .wait = 6.5, .submit = 0.375, .skipped = 0.0625};
    f.longestFrame = 31;
    Array<StatsPart> parts = statsParts(f);
    CHECK(valuesOf(parts[0], "thread") == "1.25/31.00");
    CHECK(valuesOf(parts[0], "wait") == "6.50/");
    CHECK(valuesOf(parts[0], "submit") == "0.38/");
    CHECK(valuesOf(parts[0], "skipped frame") == "0.06/");
}

TEST_CASE("the statistics show the threads' work by name: how many ran, the average and the longest") {
    FrameFigures f{};
    f.work.push(WorkFigure{.name = "layout.scene", .count = 4, .total = 14, .longest = 9.25});
    f.work.push(WorkFigure{.name = "dom.task", .count = 2, .total = 0.5, .longest = 0.375});
    f.work.push(WorkFigure{.name = "css.restyle"});
    Array<StatsPart> parts = statsParts(f);
    const StatsPart& work = partOf(parts, "Work");
    CHECK(work.side == StatsSide_Time);
    CHECK(work.columns.count() == 3);
    // A kind that did not run this second keeps its row, with no values.
    CHECK(labelsOf(work) == "css.restyle,dom.task,layout.scene");
    CHECK(valuesOf(work, "layout.scene") == "4/3.50/9.25");
    CHECK(valuesOf(work, "dom.task") == "2/0.25/0.38");
    CHECK(valuesOf(work, "css.restyle") == "//");
    String line = statsLine(parts);
    CHECK(prStringContains(line, "work.layout.scene=4/3.50/9.25"));
    CHECK(!prStringContains(line, "css.restyle"));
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
    CHECK(prStringFind(line, "frame.thread=2.31 frame.GPU=1.20 gpu.layers=7/0.05×") == 0);
    CHECK(has("frames.per-second=59.9 frames.rendered=1234 frames.handled=1300 frames.skipped=40 frames.input=52"));
    CHECK(has("gpu.masks=23/0.05×"));
    CHECK(has("draw.kept-held=0.04× "));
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
        // Two sides of about 240 px, each as tall as its parts.
        CHECK(prRectWidth(box) < 540);
        CHECK(prRectHeight(box) < 520);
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
