// The fixture of the layout tree tests: a tree over Arimo, and helpers that build and measure boxes.

#pragma once

#include "pr/array.h"
#include "pr/draw_items.h"
#include "pr/draw_picture.h"
#include "pr/layout_query.h"
#include "pr/layout_scene.h"
#include "pr/layout_style.h"
#include "pr/layout_tree.h"
#include "pr/mem.h"
#include "pr/sort.h"
#include "pr/span.h"
#include "pr/string.h"
#include "pr/string_view.h"
#include "pr/text_builtin.h"

#include "layout/src/layout_tree.h"
#include "tools/harness/harness_draw.h"
#include "tools/harness/harness_textures.h"
#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace harness;
using namespace pr;

// Verifies the tree's incremental work, and reports the first difference if there is one.
inline bool verified(PrLayoutTree* tree) {
    PrLayoutTreeDifference difference{};
    bool same = prLayoutTreeVerify(tree, &difference);
    if (!same) {
        PrStringView what = prRawStringView(&difference.what);
        MESSAGE("node " << uint32_t(difference.node) << ": " << String(what));
        prRawStringReset(&difference.what);
    }
    return same;
}

struct Fixture;

// Returns the most recently made fixture that is still live. The helpers that build styles outside a test's fixture
// read it.
inline Fixture* PR_NULLABLE& currentFixture() {
    static Fixture* PR_NULLABLE current = nullptr;
    return current;
}

// A tree over Arimo, the default family, which styles the content of size query containers with `styler`. Arimo is
// aliased (prFontIsAliased) if `aliased` is set.
struct Fixture {
    Fixture* PR_NULLABLE previous = currentFixture();
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrTextShaper* shaper = prTextBuiltinCreate();
    PrLayoutTree* PR_NULLABLE tree = nullptr;
    PrLayoutNode root = kPrLayoutNodeNone;  // the last element created with no parent, which layout lays out

    // The text fonts that textFont made, each made once for its inputs, so that equal fonts are one font group.
    struct Made {
        String key;
        PrTextFont* font;
    };
    Array<Made> made;

    explicit Fixture(bool aliased = false, PrLayoutStyler styler = {}) {
        PrStringView path = PR_FONTS_DIR "/Arimo-Regular.ttf";
        const PrFont* PR_NULLABLE font = nullptr;
        PrFontDerivation derivation = prFontDerivationDefault();
        derivation.aliased = aliased;
        derivation.overrides = PrFontOverrideFlag_Aliased;
        REQUIRE(prFontCreate(openFile(path), 0, &derivation, &font) == PrStatus_Ok);
        PrFontFaceDescriptor descriptor = prFontFaceDescriptorDefault();
        prFontSetAdd(fonts, &descriptor, font);
        prFontRelease(font);
        prFontSetSetDefaultFamily(fonts, prFontFamilyFromName("Arimo"));
        PrTextFontDesc defaultFontDesc{.set = fonts, .style = prFontStyleDefault()};
        PrTextFont* defaultFont = prTextFontCreate(&defaultFontDesc);
        PrLayoutTreeDesc desc{.font = defaultFont, .shaper = shaper, .targetPixelRatio = 1, .styler = styler};
        tree = prLayoutTreeCreate(&desc);
#if PR_ASSERTIONS
        // Every layout path is checked for references that a styler's changes would leave stale.
        layoutTreeSetRelocatesEachBox(tree, true);
#endif
        // The default font is textFont's font of its size and nothing else, so that text in the default style is set in
        // one font.
        made.push(Made{keyOf(defaultFontDesc.style.size, {}, 0, kPrFontWeightNormal), defaultFont});
        currentFixture() = this;
    }

    ~Fixture() {
        currentFixture() = previous;
        prLayoutTreeDestroy(tree);
        for (const Made& m : made)
            prTextFontRelease(m.font);
        prTextShaperDestroy(shaper);
        prFontSetDestroy(fonts);
    }

    // Adds the faces of the font file `file` to the set, as the family that the file names, and returns that family,
    // whose name is `name`.
    PrFontFamily family(PrStringView file, PrStringView name) {
        String path = format("{}/{}", PR_FONTS_DIR, file);
        const PrFont* PR_NULLABLE font = nullptr;
        REQUIRE(prFontCreate(openFile(path), 0, nullptr, &font) == PrStatus_Ok);
        PrFontFaceDescriptor descriptor = prFontFaceDescriptorDefault();
        prFontSetAdd(fonts, &descriptor, font);
        prFontRelease(font);
        return prFontFamilyFromName(name);
    }

    // Returns the key by which textFont keeps a text font.
    static String keyOf(float size, Span<const PrFontFamily> families, PrLocale locale, float weight) {
        String key = format("{:.6f}/{:.6f}/{}", size, weight, locale);
        for (const PrFontFamily& family : families)
            formatTo(key, "/{}:{}", int(family.generic), family.name);
        return key;
    }

    // Returns the text font of `families`, then the set's default family, at `size` px, `weight` and `locale`. It is
    // made once for its inputs and held until the fixture ends.
    PrTextFont* textFont(float size, Span<const PrFontFamily> families = {}, PrLocale locale = 0,
            float weight = kPrFontWeightNormal) {
        String key = keyOf(size, families, locale, weight);
        for (const Made& m : made) {
            if (m.key == key)
                return m.font;
        }
        PrFontStyle style = prFontStyleDefault();
        style.size = size;
        style.weight = weight;
        PrTextFontDesc desc{
            .set = fonts,
            .families = families.data(),
            .familyCount = families.count(),
            .style = style,
            .locale = locale,
        };
        made.push(Made{move(key), prTextFontCreate(&desc)});
        return made.last().font;
    }

    uint32_t style(const PrLayoutBoxStyle& box, const PrLayoutDecorationStyle* PR_NULLABLE decoration = nullptr,
            const PrLayoutEffectStyle* PR_NULLABLE effects = nullptr, const PrLayoutFontStyle* PR_NULLABLE font = nullptr,
            const PrLayoutFlexStyle* PR_NULLABLE flex = nullptr) {
        PrLayoutStyle record = prLayoutStyleDefault();
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
        if (decoration != nullptr)
            record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(tree, decoration);
        if (effects != nullptr)
            record.groups[PrLayoutGroup_Effect] = prLayoutEffectStyleIntern(tree, effects);
        if (font != nullptr)
            record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(tree, font);
        if (flex != nullptr)
            record.groups[PrLayoutGroup_Flex] = prLayoutFlexStyleIntern(tree, flex);
        return prLayoutStyleIntern(tree, &record);
    }

    PrLayoutNode element(PrLayoutNode parent, const PrLayoutBoxStyle& box,
            const PrLayoutDecorationStyle* PR_NULLABLE decoration = nullptr,
            const PrLayoutEffectStyle* PR_NULLABLE effects = nullptr, const PrLayoutFontStyle* PR_NULLABLE font = nullptr,
            const PrLayoutFlexStyle* PR_NULLABLE flex = nullptr) {
        PrLayoutNode node = prLayoutNodeCreateElement(tree, parent, style(box, decoration, effects, font, flex));
        if (parent == kPrLayoutNodeNone)
            root = node;
        return node;
    }

    // Lays out the root in a viewport of `extent`.
    void layout(PrLayoutVec extent) {
        PrLayoutViewport viewport{.root = root, .extent = extent};
        prLayoutTreeLayout(tree, &viewport, nullptr, 0);
    }

    PrLayoutNode text(PrLayoutNode parent, PrStringView value) {
        return prLayoutNodeCreateText(tree, parent, value);
    }

    PrRect bounds(PrLayoutNode node) {
        return prLayoutRectToPx(prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Viewport));
    }

    // Returns the topmost node at `point`, or none.
    PrLayoutNode hit(PrVec2 point) {
        PrLayoutNode node = kPrLayoutNodeNone;
        prLayoutTreeHitTest(tree, prLayoutVecFromPx(point), &node, 1);
        return node;
    }
};

// Returns the current fixture's text font of `families` at `size` px, `weight` and `locale` (Fixture::textFont).
inline PrTextFont* textFontOf(float size, Span<const PrFontFamily> families = {}, PrLocale locale = 0,
        float weight = kPrFontWeightNormal) {
    Fixture* PR_NULLABLE f = currentFixture();
    REQUIRE(f != nullptr);
    return f->textFont(size, families, locale, weight);
}

// Returns a block box, of `height` if one is given, or an inline box.
inline PrLayoutBoxStyle block() {
    PrLayoutBoxStyle box = prLayoutBoxStyleDefault();
    box.display = PrLayoutDisplay_Block;
    return box;
}
inline PrLayoutBoxStyle block(float height) {
    PrLayoutBoxStyle box = block();
    box.height = prLayoutLengthPx(height);
    return box;
}
inline PrLayoutBoxStyle inlineBox() {
    return prLayoutBoxStyleDefault();
}

// Interns the table group of `fragmentation` and the initial table values, which holds a box's fragmentation values.
inline PrLayoutGroupIndex fragmentationGroup(PrLayoutTree* tree, const PrLayoutFragmentationStyle& fragmentation) {
    PrLayoutTableStyle table = prLayoutTableStyleDefault();
    table.fragmentation = fragmentation;
    return prLayoutTableStyleIntern(tree, &table);
}

// Sets the box's block-start and block-end margins.
inline void setMargins(PrLayoutBoxStyle& box, float top, float bottom) {
    box.margin[PrRectSide_Top] = prLayoutLengthPx(top);
    box.margin[PrRectSide_Bottom] = prLayoutLengthPx(bottom);
}

// Returns a decoration with a background of `color`.
inline PrLayoutDecorationStyle background(PrColor color) {
    PrLayoutDecorationStyle decoration = prLayoutDecorationStyleDefault();
    decoration.background = prColor16FromColor(color);
    return decoration;
}

// Returns a vector of pixels in units.
inline PrLayoutVec px(float x, float y) {
    return prLayoutVecFromPx(PrVec2{x, y});
}

// Returns a scroll offset of pixels in units.
inline PrLayoutScrollVec scrollPx(float x, float y) {
    return prLayoutScrollVecFromVec(px(x, y));
}

// Returns the scroll offset of `element` in pixels.
inline PrVec2 scrollOf(const PrLayoutTree* tree, PrLayoutNode element) {
    return prLayoutScrollVecToPxFloat(prLayoutNodeScroll(tree, element));
}

// Returns natural dimensions in pixels, each negative for none.
inline PrLayoutNaturalSize natural(float width, float height, float ratio = 0) {
    PrLayoutNaturalSize size = prLayoutNaturalSizeNone();
    if (width >= 0)
        size.width = prLayoutUnitFromPx(width);
    if (height >= 0)
        size.height = prLayoutUnitFromPx(height);
    size.ratio = ratio;
    return size;
}

// Creates a replaced element under `parent` styled by `box`, with the natural dimensions `size`.
inline PrLayoutNode replaced(Fixture& f, PrLayoutNode parent, const PrLayoutBoxStyle& box, PrLayoutNaturalSize size,
        const PrLayoutDecorationStyle* PR_NULLABLE decoration = nullptr) {
    PrLayoutNode node = prLayoutNodeCreateReplaced(f.tree, parent, f.style(box, decoration));
    prLayoutNodeSetNaturalSize(f.tree, node, size);
    return node;
}

// Returns content of `color` filling a natural space of `width` by `height` pixels, with a reference for the caller.
inline PrLayoutContent solid(PrColor color, float width, float height) {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    prDrawShape(recorder, prDrawGeometryRect(PrRect{0, 0, width, height}), {.color = color});
    PrLayoutContent content{};
    content.kind = PrLayoutContentKind_Picture;
    content.picture = prDrawRecorderFinish(recorder);
    prDrawRecorderDestroy(recorder);
    return content;
}

// Checks each edge of `actual`.
inline void checkRect(PrRect actual, double left, double top, double right, double bottom) {
    CHECK(double(actual.left) == doctest::Approx(left));
    CHECK(double(actual.top) == doctest::Approx(top));
    CHECK(double(actual.right) == doctest::Approx(right));
    CHECK(double(actual.bottom) == doctest::Approx(bottom));
}

// A picture that a test paints, which it releases when it goes.
struct Painting {
    const PrDrawPicture* picture;

    explicit Painting(const PrDrawPicture* painted) : picture(painted) {}
    ~Painting() { prDrawPictureRelease(picture); }
    Painting(const Painting&) = delete;
    Painting& operator=(const Painting&) = delete;

    // Returns what the picture draws as text (prDrawPictureDump).
    String dump() const { return harnessPictureDump(picture); }
};

// Returns what the tree paints (prLayoutTreePaint).
inline Painting paintTree(PrLayoutTree* tree) {
    return Painting(prLayoutTreePaint(tree));
}

// A glyph that a picture draws: its id, its origin in the root's space, and the em size of its run.
struct DrawnGlyph {
    uint16_t id;
    double x;
    double y;
    float size;
    const PrFont* font;
};

// Appends the glyphs that `picture` draws, in the order it draws them, including through the pictures it plays.
// Transforms compose as a renderer composes them, snapping included (prDrawPlacePush).
inline void appendGlyphs(const PrDrawPicture* picture, Array<DrawnGlyph>& out) {
    harnessWalkPicture(picture, [&](PrDrawItem item, const PrDrawPlace& space) {
        if (prDrawItemKind(item) != PrDrawItemKind_Glyphs)
            return;
        const PrFontGlyphRun& run = prDrawItemGlyphs(item)->run;
        const PrDAffine2& t = space.transform;
        for (uint32_t g = 0; g < run.glyphCount; ++g) {
            double x = double(run.glyphs[g].position.x);
            double y = double(run.glyphs[g].position.y);
            double drawnX = t.a * x + t.c * y + t.e;
            double drawnY = t.b * x + t.d * y + t.f;
            out.push(DrawnGlyph{run.glyphs[g].id, drawnX, drawnY, run.size, run.font});
        }
    });
}

// Returns the glyphs that the tree paints, in the order it paints them.
inline Array<DrawnGlyph> drawnGlyphs(PrLayoutTree* tree) {
    Painting painted = paintTree(tree);
    Array<DrawnGlyph> drawn;
    appendGlyphs(painted.picture, drawn);
    return drawn;
}

// Returns the ids of the glyphs that the tree paints, in visual order: by line from the top, and from the left along
// each line. A line paints its fragments in tree order, so on a bidi line the painting order is not the visual order.
inline Array<uint16_t> paintedGlyphs(PrLayoutTree* tree) {
    Array<DrawnGlyph> drawn = drawnGlyphs(tree);
    // Glyphs at the same point keep their painting order: the sort orders by index after position.
    Array<uint32_t> order(drawn.count());
    for (uint32_t i = 0; i < order.count(); ++i)
        order[i] = i;
    sortItems(order.span(), [&](uint32_t a, uint32_t b) {
        const DrawnGlyph& ga = drawn[a];
        const DrawnGlyph& gb = drawn[b];
        if (ga.y != gb.y)
            return ga.y < gb.y;
        if (ga.x != gb.x)
            return ga.x < gb.x;
        return a < b;
    });
    Array<uint16_t> ids;
    for (uint32_t i : order)
        ids.push(drawn[i].id);
    return ids;
}

// A line that the tree paints: the left of its leftmost glyph, and the width from there to the right of its rightmost.
struct PaintedLine {
    double left;
    double width;
};

// Returns the lines that the tree paints in `font`, a font whose every glyph is a square of its size, such as Ahem,
// from the top. Spaces are left out.
inline Array<PaintedLine> paintedLines(PrLayoutTree* tree, const PrLayoutFontStyle& font) {
    uint16_t space = prFontCodePointGlyph(prTextFontMatchedFont(font.font, 0), ' ');
    Array<DrawnGlyph> drawn;
    for (const DrawnGlyph& glyph : drawnGlyphs(tree))
        if (glyph.id != space)
            drawn.push(glyph);
    sortItems(drawn.span(), [](const DrawnGlyph& a, const DrawnGlyph& b) {
        return a.y != b.y ? a.y < b.y : a.x < b.x;
    });
    Array<PaintedLine> lines;
    for (uint32_t i = 0; i < drawn.count();) {
        uint32_t end = i;
        while (end < drawn.count() && drawn[end].y == drawn[i].y)
            ++end;
        double right = drawn[end - 1].x + double(drawn[end - 1].size);
        lines.push(PaintedLine{drawn[i].x, right - drawn[i].x});
        i = end;
    }
    return lines;
}

// Returns the tree's offsets for the scroll containers of its scene.
inline Array<PrLayoutSceneScroll> treeScrolls(const PrLayoutTree* tree, const PrLayoutScene* scene) {
    Array<PrLayoutSceneScroll> scrolls(prLayoutSceneScrolls(tree, scene, nullptr, 0));
    prLayoutSceneScrolls(tree, scene, scrolls.data(), scrolls.count());
    return scrolls;
}

// Renders the tree onto `width` by `height` RGBA pixels, on the tests' memory device. The tree's images realize in the
// tests' texture cache on that device (harnessMemoryTextures).
inline Array<uint8_t> render(PrLayoutTree* tree, uint32_t width, uint32_t height) {
    prLayoutTreeSetTextures(tree, harnessMemoryTextures());
    Painting painted = paintTree(tree);
    Array<uint8_t> bytes(size_t(width) * height * 4);
    PrPixels into{bytes.data(), size_t(width) * 4, {width, height}};
    REQUIRE(harnessRenderPicture(painted.picture, into) == PrStatus_Ok);
    return bytes;
}

// Returns the RGBA bytes of the pixel at `x`, `y` of `bytes`, which is `width` pixels wide, as text.
inline String pixel(PrByteView bytes, uint32_t width, uint32_t x, uint32_t y) {
    const uint8_t* p = bytes.data + (size_t(y) * width + x) * 4;
    return format("{} {} {} {}", p[0], p[1], p[2], p[3]);
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
