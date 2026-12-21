// Hit testing against what is drawn: a point where an element is hit is a point that the element paints, and the
// reverse, for clips, clip paths, corners and transforms (css-masking-1/#clipping-paths,
// css-backgrounds-3/#corner-clipping, css-overflow-3/#corner-clipping, css-transforms-1/#transform-rendering).

#include "pr/array.h"
#include "pr/css_presentation.h"
#include "pr/draw_list.h"
#include "pr/draw_renderer.h"
#include "pr/html.h"
#include "pr/html_page.h"
#include "pr/layout_query.h"
#include "pr/layout_tree.h"
#include "pr/span.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/text_harfbuzz.h"

#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_textures.h"
#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// The extent of a document's viewport and of its rendering, in pixels.
constexpr uint32_t kExtent = 200;

// A document laid out and rendered by the cpu backend on a black canvas. Its element `t` is painted pure red.
struct Probed {
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrTextShaper* shaper = prTextHarfBuzzCreate();
    PrTextFont* defaultFont = nullptr;
    PrDomAgent* agent = nullptr;
    PrDomDocument* document = nullptr;
    PrCssPresentation* presentation = nullptr;
    Array<uint8_t> pixels;

    explicit Probed(PrStringView body) {
        String path = format("{}/Tinos-Regular.ttf", PR_FONTS_DIR);
        const PrFont* font = nullptr;
        REQUIRE(prFontCreate(openFile(path), 0, nullptr, &font) == PrStatus_Ok);
        PrFontFaceDescriptor descriptor = prFontFaceDescriptorDefault();
        prFontSetAdd(fonts, &descriptor, font);
        prFontRelease(font);
        prFontSetSetDefaultFamily(fonts, prFontFamilyFromName("Tinos"));
        PrTextFontDesc defaultFontDesc{.set = fonts, .style = prFontStyleDefault()};
        defaultFont = prTextFontCreate(&defaultFontDesc);
        String html = format("<style>html {{ background: black }} body {{ margin: 0 }} #t {{ background: red }}</style>{}",
            body);
        document = prHtmlDomParserParseFromString(nullptr, html, PrHtmlDomParserSupportedType_TextHtml);
        agent = prDomAgentCreate(manualClock(), nullptr);
        uint32_t sheetCount = 0;
        const PrCssUserAgentSheet* sheets = prHtmlUserAgentSheets(&sheetCount);
        PrCssPresentationDesc desc{
            .document = document,
            .font = defaultFont,
            .shaper = shaper,
            .agent = agent,
            .userAgentSheets = sheets,
            .userAgentSheetCount = sheetCount,
        };
        presentation = prCssPresentationCreate(&desc);
        prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{float(kExtent), float(kExtent)}));
        PrDrawList* list = prDrawListCreate();
        prLayoutTreePaint(prCssPresentationTree(presentation), list);
        pixels = Array<uint8_t>(size_t(kExtent) * kExtent * 4);
        PrDrawRenderer* cpu = harnessMemoryRenderer();
        PrPixels into{pixels.data(), size_t(kExtent) * 4, {kExtent, kExtent}};
        REQUIRE(prDrawRendererRenderPixels(cpu, list, into, PrPixelFormat_Rgba8) == PrStatus_Ok);
        prDrawRendererDestroy(cpu);
        prDrawListRelease(list);
    }

    ~Probed() {
        prCssPresentationDestroy(presentation);
        prDomDocumentRelease(document);
        prDomAgentDestroy(agent);
        prTextFontRelease(defaultFont);
        prTextShaperDestroy(shaper);
        prFontSetDestroy(fonts);
    }

    // Returns the layout node that presents the element with `id`.
    PrLayoutNode node(const char* id) {
        PrDomElement* element = prDomNodeGetElementById(prDomDocumentAsNode(document), id);
        REQUIRE(element != nullptr);
        return prCssPresentationLayoutNode(presentation, prDomElementAsNode(element));
    }

    // Returns true if a hit test at `point` finds `node` among the boxes there.
    bool hits(PrLayoutNode node, PrVec2 point) {
        PrLayoutNode found[16];
        PrLayoutTree* tree = prCssPresentationTree(presentation);
        uint32_t count = prLayoutTreeHitTest(tree, prLayoutVecFromPx(point), found, 16);
        for (uint32_t i = 0; i < count && i < 16; ++i) {
            if (found[i] == node)
                return true;
        }
        return false;
    }
};

// Returns true if the pixel at `x`, `y` is pure red, as `t` paints it.
bool redAt(const Array<uint8_t>& pixels, uint32_t x, uint32_t y) {
    const uint8_t* p = pixels.data() + (size_t(y) * kExtent + x) * 4;
    return p[0] == 255 && p[1] == 0 && p[2] == 0 && p[3] == 255;
}

// Returns true if the pixel at `x`, `y` has no red, which `t` does not paint.
bool clearAt(const Array<uint8_t>& pixels, uint32_t x, uint32_t y) {
    return pixels.data()[(size_t(y) * kExtent + x) * 4] == 0;
}

// Returns true if the pixel at `x`, `y`, or one beside it, is neither red nor clear: an antialiased edge.
bool nearEdge(const Array<uint8_t>& pixels, uint32_t x, uint32_t y) {
    for (uint32_t v = y > 0 ? y - 1 : 0; v <= y + 1 && v < kExtent; ++v) {
        for (uint32_t u = x > 0 ? x - 1 : 0; u <= x + 1 && u < kExtent; ++u) {
            if (!redAt(pixels, u, v) && !clearAt(pixels, u, v))
                return true;
        }
    }
    return false;
}

// The pixels within this distance of an edge of what `t` paints are probed. Farther from the edges, painting and hit
// testing answer from the same box, so a disagreement shows at the edges first.
constexpr uint32_t kProbedBand = 4;

// Returns a mask of the pixels within kProbedBand of an edge of what `t` paints: a pixel whose red differs from a
// neighbor's.
Array<bool> edgeBand(const Array<uint8_t>& pixels) {
    Array<bool> band(kExtent * kExtent);
    for (uint32_t y = 0; y < kExtent; ++y) {
        for (uint32_t x = 0; x < kExtent; ++x) {
            bool red = redAt(pixels, x, y);
            bool edge = (x + 1 < kExtent && redAt(pixels, x + 1, y) != red) ||
                (y + 1 < kExtent && redAt(pixels, x, y + 1) != red);
            if (!edge)
                continue;
            for (uint32_t v = y > kProbedBand ? y - kProbedBand : 0; v <= y + kProbedBand && v < kExtent; ++v) {
                for (uint32_t u = x > kProbedBand ? x - kProbedBand : 0; u <= x + kProbedBand && u < kExtent; ++u)
                    band[v * kExtent + u] = true;
            }
        }
    }
    return band;
}

// Probes the center of each pixel near an edge of the document's rendering (edgeBand). A pixel that `t` paints pure red
// must hit `t`, and a pixel without red must not. Near an antialiased edge, either may answer: the pixels of the edge
// are partly covered, and painting snaps a box's edges to whole pixels, which moves its corners by up to half a pixel.
// Returns the number of pixels where the two disagree, and reports the first few.
uint32_t disagreements(PrStringView body) {
    Probed probed(body);
    PrLayoutNode target = probed.node("t");
    Array<bool> band = edgeBand(probed.pixels);
    uint32_t wrong = 0;
    uint32_t painted = 0;
    for (uint32_t y = 0; y < kExtent; ++y) {
        for (uint32_t x = 0; x < kExtent; ++x) {
            bool red = redAt(probed.pixels, x, y);
            painted += red ? 1 : 0;
            if (!band[y * kExtent + x] || nearEdge(probed.pixels, x, y))
                continue;
            bool hit = probed.hits(target, PrVec2{float(x) + 0.5f, float(y) + 0.5f});
            if (hit != red) {
                if (++wrong <= 4)
                    MESSAGE("at " << x << ", " << y << (red ? " painted, not hit" : " hit, not painted"));
            }
        }
    }
    // A document that paints nothing of `t` tests nothing.
    CHECK(painted > 0);
    return wrong;
}

// Returns the number of disagreements over all of `bodies`, each checked as a case of its own.
uint32_t disagreements(Span<const char* const> bodies) {
    uint32_t wrong = 0;
    for (const char* body : bodies) {
        CAPTURE(body);
        uint32_t found = disagreements(PrStringView(body));
        CHECK(found == 0);
        wrong += found;
    }
    return wrong;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("an element inside an overflow clip with rounded corners is hit where the clip shows it") {
    // The clip is the padding box, whose corners are the border's corners less its widths, grown by the clip's margin.
    const char* const bodies[] = {
        "<div style='position: absolute; left: 20.3px; top: 20.6px; width: 120px; height: 100px; "
            "border-radius: 30px 50px / 20px 40px; overflow: hidden'><div id=t style='height: 200px'></div></div>",
        "<div style='position: absolute; left: 20px; top: 20px; width: 120px; height: 100px; border: solid blue; "
            "border-width: 8px 20px 4px 12px; border-radius: 40px; overflow: hidden'><div id=t style='height: 200px'></div>"
            "</div>",
        "<div style='position: absolute; left: 20px; top: 20px; width: 120px; height: 100px; border: 30px solid blue; "
            "border-radius: 20px 60px; overflow: hidden'><div id=t style='height: 300px'></div></div>",
        "<div style='position: absolute; left: 20px; top: 20px; width: 120px; height: 100px; border-radius: 40px; "
            "overflow: clip; overflow-clip-margin: 10px'><div id=t style='margin: -30px; height: 200px'></div></div>",
        "<div style='margin: 20px; width: 120px; height: 100px; border-radius: 40px; corner-shape: bevel; "
            "overflow: hidden'><div id=t style='height: 200px'></div></div>",
        "<div style='height: 100px; width: 150px; overflow: hidden; border-radius: 30px'><div style='height: 300px; "
            "width: 400px; margin-top: -40px'><div id=t style='height: 300px'></div></div></div>",
    };
    CHECK(disagreements(bodies) == 0);
}

TEST_CASE("an element with rounded corners and borders is hit within its border box's corners") {
    const char* const bodies[] = {
        "<div id=t style='margin: 20.4px; width: 100px; height: 90px; border: 10px solid red; "
            "border-radius: 40px / 25px'></div>",
        "<div id=t style='margin: 20px; width: 100px; height: 90px; border: 6px solid red; border-radius: 50%'></div>",
        "<div id=t style='margin: 20px; width: 120px; height: 100px; border-radius: 40px; corner-shape: bevel'></div>",
        "<div id=t style='margin: 20px; width: 120px; height: 100px; border-radius: 40px; corner-shape: squircle'></div>",
        "<div id=t style='margin: 20px; width: 120px; height: 100px; border-radius: 40px; corner-shape: scoop'></div>",
    };
    CHECK(disagreements(bodies) == 0);
}

TEST_CASE("an element with a clip path of a shape or a box is hit where the clip path shows it") {
    const char* const shapes[] = {
        "circle(40%)",
        "ellipse(30% 40% at 40% 60%)",
        "inset(10px 20px 5px 15px round 15px 30px)",
        "polygon(10% 0, 100% 20%, 80% 100%, 0 70%)",
        "path('M 10 10 L 110 30 L 60 90 Z')",
        "xywh(10px 5px 80% 70% round 20px)",
        "rect(10px 90% 80px 15px round 25%)",
        "circle(50% at 30% 40%) content-box",
        "inset(5% round 20%) border-box",
        "padding-box",
        "margin-box",
    };
    for (const char* shape : shapes) {
        CAPTURE(shape);
        String body = format("<div id=t style='margin: 30.25px; width: 120px; height: 100px; padding: 6px; "
            "border: 4px solid red; border-radius: 30px; clip-path: {}'></div>", shape);
        CHECK(disagreements(PrStringView(body)) == 0);
    }
}

TEST_CASE("a transformed element with rounded corners is hit where it is drawn") {
    const char* const bodies[] = {
        "<div id=t style='position: absolute; left: 50px; top: 50px; width: 100px; height: 80px; border-radius: 20px; "
            "transform: rotate(30deg)'></div>",
        "<div id=t style='position: absolute; left: 40px; top: 50px; width: 100px; height: 80px; "
            "transform: skewX(20deg) scale(1.2, 0.8)'></div>",
        "<div id=t style='position: absolute; left: 50px; top: 50px; width: 100px; height: 80px; "
            "clip-path: circle(45%); transform: rotate(-20deg)'></div>",
        "<div id=t style='position: absolute; left: 30px; top: 30px; width: 100px; height: 100px; "
            "transform: perspective(200px) rotateY(40deg); border-radius: 20px'></div>",
    };
    CHECK(disagreements(bodies) == 0);
}

TEST_CASE("an element under nested clips is hit where every clip shows it") {
    const char* const bodies[] = {
        "<div style='position: absolute; left: 30px; top: 30px; width: 140px; height: 140px; overflow: hidden; "
            "border-radius: 30px; transform: rotate(15deg)'><div style='margin: 20px; height: 100px; overflow: hidden; "
            "border-radius: 50px 10px'><div id=t style='height: 300px'></div></div></div>",
        "<div style='position: absolute; left: 10px; top: 10px; width: 160px; height: 160px; clip-path: circle(50%)'>"
            "<div style='margin: 10px; height: 140px; overflow: hidden; border-radius: 40px'>"
            "<div id=t style='height: 300px; clip-path: inset(10px round 30px)'></div></div></div>",
    };
    CHECK(disagreements(bodies) == 0);
}

TEST_CASE("an element under a clip rectangle is hit within it") {
    CHECK(disagreements("<div id=t style='position: absolute; left: 20px; top: 20px; width: 150px; height: 150px; "
        "clip: rect(10.4px, 120.6px, 100.7px, 30px)'></div>") == 0);
}

TEST_CASE("an inline box is hit within the corners of its parts, which are square where it breaks") {
    CHECK(disagreements("<div style='width: 130px; font-size: 20px; line-height: 30px; margin: 20px'>aa "
        "<span id=t style='color: red; border-radius: 8px; padding: 4px'>xx xx xx xx xx xx xx</span></div>") == 0);
}

TEST_CASE("an inline box is hit where its clip path shows it, over the box of all its parts") {
    const char* const shapes[] = {"circle(40%)", "inset(3px round 8px)", "polygon(0 0, 100% 30%, 20% 100%)"};
    for (const char* shape : shapes) {
        CAPTURE(shape);
        String body = format("<div style='width: 130px; font-size: 20px; line-height: 30px; margin: 20px'>aa "
            "<span id=t style='color: red; clip-path: {}'>xx xx xx xx xx xx xx</span></div>", shape);
        CHECK(disagreements(PrStringView(body)) == 0);
    }
}

TEST_CASE("a box broken across columns clips its content to corners that are square where it breaks") {
    // The first column's part breaks at its bottom (css-break-4/#break-decoration).
    Probed probed("<div style='columns: 2; column-fill: auto; column-gap: 10px; width: 190px; height: 120px; "
        "margin: 10px'><div style='height: 200px; border-radius: 30px; overflow: clip'><div id=t style='height: 400px'>"
        "</div></div></div>");
    CHECK(redAt(probed.pixels, 11, 128));
    CHECK(redAt(probed.pixels, 98, 128));
    CHECK(!redAt(probed.pixels, 11, 11));
    CHECK(!redAt(probed.pixels, 98, 11));
}

TEST_CASE("a box that clips and breaks across columns paints and is hit in each column, within that column's part") {
    // Each part clips its content to its own padding box (css-break-4/#break-decoration). The first part's content
    // reaches past the column's edge into the second column, below the second part, where nothing shows it.
    const char* const clips[] = {
        "overflow: clip",
        "overflow: clip; border-radius: 20px",
        "overflow-x: clip",
        "overflow: clip; border: 5px solid blue",
    };
    for (const char* clip : clips) {
        CAPTURE(clip);
        String body = format("<div style='columns: 2; column-gap: 10px; width: 190px; height: 120px; margin: 10px'>"
            "<div style='height: 200px; {}'><div id=t style='height: 200px; width: 150px'></div></div></div>", clip);
        Probed probed{PrStringView(body)};
        CHECK(redAt(probed.pixels, 50, 60));
        CHECK(redAt(probed.pixels, 150, 50));
        CHECK(!redAt(probed.pixels, 105, 60));
        CHECK(!redAt(probed.pixels, 150, 110));
        CHECK(disagreements(PrStringView(body)) == 0);
    }
}
