#include "pr/draw_items.h"
#include "pr/draw_picture.h"
#include "pr/layout_animation.h"
#include "pr/layout_compositor.h"
#include "pr/layout_query.h"
#include "pr/layout_scene.h"
#include "pr/layout_style.h"
#include "pr/layout_tree.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/path_data.h"
#include "pr/string_ops.h"
#include "pr/text_builtin.h"
#include "pr/texture.h"
#include "pr/thread.h"

#include "layout/src/layout_paint.h"
#include "layout/src/layout_tree.h"
#include "layout/tests/layout_fixture.h"
#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_textures.h"
#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// Returns a transform that turns a box by `radians` about its y axis, or about its x axis if `aboutX` is set.
PrLayoutTransform turned(float radians, bool aboutX = false) {
    PrLayoutTransformList list{};
    list.count = 1;
    list.functions[0].kind = PrLayoutTransformKind_Rotate;
    list.functions[aboutX ? 0 : 0].values[aboutX ? 0 : 1] = 1;
    list.functions[0].values[3] = radians;
    return prLayoutTransformListTransform(&list);
}

// Returns a translation of a box by `z` pixels along its z axis.
PrLayoutTransform translatedZ(float z) {
    PrLayoutTransformList list{};
    list.count = 1;
    list.functions[0].kind = PrLayoutTransformKind_Translate;
    list.functions[0].values[2] = z;
    return prLayoutTransformListTransform(&list);
}

// Returns a 40px square block that gives its children a perspective of `distance` about its center.
PrLayoutBoxStyle square() {
    PrLayoutBoxStyle box = block(40);
    box.width = prLayoutLengthPx(40);
    return box;
}

PrLayoutEffectStyle perspective(float distance) {
    PrLayoutEffectStyle effects = prLayoutEffectStyleDefault();
    effects.perspective = distance;
    return effects;
}

// Returns a box style with a perspective, which is a containing block for all descendants.
PrLayoutBoxStyle perspectiveBox() {
    PrLayoutBoxStyle box = square();
    box.transformed = true;
    return box;
}

// Returns the number of projected groups in the tree's painting.
uint32_t projectedGroups(PrLayoutTree* tree) {
    Painting painted = paintTree(tree);
    PrRawString dump = prDrawPictureDump(painted.picture);
    uint32_t count = 0;
    PrStringView rest = prRawStringView(&dump);
    for (size_t at = prStringFind(rest, " projection"); at != rest.size; at = prStringFind(rest, " projection")) {
        ++count;
        rest = prStringSlice(rest, at + 1, rest.size - at - 1);
    }
    prRawStringReset(&dump);
    return count;
}

// A clock that the test steps, and the frames that a compositor presented to it, rendered.
struct Host {
    double now = 0;
    VariableClock clock{&now};
    uint32_t presented = 0;
    uint32_t wanted = 0;            // the times the compositor came to want a frame
    Array<uint8_t> pixels;
};

void hostWantFrame(void* PR_NULLABLE context) {
    ++static_cast<Host*>(context)->wanted;
}

// The host's target is at one pixel per px.
PrAffine2 hostTarget(void* PR_NULLABLE) {
    return prAffine2Identity();
}

void hostPresent(void* PR_NULLABLE context, const PrDrawPlay* play, PrColor16) {
    Host* host = static_cast<Host*>(context);
    ++host->presented;
    host->pixels.clear();
    host->pixels.resize(20 * 20 * 4);
    PrPixels into{host->pixels.data(), size_t(20) * 4, {20, 20}};
    harnessRenderPlay(*play, into);
}

// Adds a compositor's scroll to the offset of the tree that `context` is (PrLayoutScrollFn).
void addScroll(void* PR_NULLABLE context, const PrLayoutScroll* scroll) {
    PrLayoutTree* tree = static_cast<PrLayoutTree*>(context);
    prLayoutNodeSetScroll(tree, scroll->node, prLayoutNodeScroll(tree, scroll->node) + scroll->delta);
}

// Commits the tree's scene for `embed`, with `tracks` on a timeline from `origin` and the tree's offsets, which include
// the compositor's scrolls up to `applied`.
void commitTree(PrLayoutCompositor* compositor, const PrLayoutTree* tree, const PrLayoutScene* scene, uint64_t embed,
        uint32_t applied, const PrLayoutTrack* PR_NULLABLE tracks = nullptr, uint32_t trackCount = 0, PrClockTime origin = {}) {
    Array<PrLayoutSceneScroll> scrolls = treeScrolls(tree, scene);
    PrLayoutCommitScene committed{
        .embed = embed,
        .scene = scene,
        .transform = prAffine2Identity(),
        .tracks = tracks,
        .trackCount = trackCount,
        .timelineOrigin = origin,
        .scrolls = scrolls.data(),
        .scrollCount = scrolls.count(),
    };
    PrLayoutCommit commit{.scenes = &committed, .sceneCount = 1, .scrollsApplied = applied};
    prLayoutCompositorCommit(compositor, &commit);
}

// Commits that the client no longer shows the content of `embed`.
void removeContent(PrLayoutCompositor* compositor, uint64_t embed) {
    PrLayoutCommit commit{.removed = &embed, .removedCount = 1};
    prLayoutCompositorCommit(compositor, &commit);
}

// Returns a font file of the checkout.
const PrFont* fontFile(const char* name) {
    String path = format("{}/{}", PR_FONTS_DIR, name);
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(openFile(path), 0, nullptr, &font) == PrStatus_Ok);
    return font;
}

// Adds a face of the family Web with `key`, loaded with `font`, as a document's font rule would.
void addWeb(Fixture& f, uint64_t key, const PrFont* font) {
    PrFontFaceDescriptor d = prFontFaceDescriptorDefault();
    d.family = "Web";
    prFontSetAddPending(f.fonts, &d, key);
    prFontSetLoaded(f.fonts, key, font);
}

// A block of text in the family Web on lines `lineHeight` px tall, and one in the default family, under a root.
struct WebAndDefault {
    PrLayoutNode web;
    PrLayoutNode webTaller;
    PrLayoutNode plain;
};

WebAndDefault webAndDefault(Fixture& f) {
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutFontStyle font = prLayoutFontStyleDefault();
    const PrFontFamily families[] = {prFontFamilyFromName("Web")};
    font.font = textFontOf(16, families);
    PrLayoutFontStyle taller = font;
    taller.lineHeight = prLayoutLineHeightPx(40);
    WebAndDefault nodes{
        f.element(root, block(), nullptr, nullptr, &font),
        f.element(root, block(), nullptr, nullptr, &taller), f.element(root, block()),
    };
    f.text(nodes.web, "Hamburgefonstiv");
    f.text(nodes.webTaller, "Hamburgefonstiv");
    f.text(nodes.plain, "Hamburgefonstiv");
    return nodes;
}

// Returns a gradient layer over `stops`, which must outlive the call that interns it.
PrLayoutBackgroundLayer gradientLayer(const PrLayoutColorStop* stops, uint32_t count) {
    PrLayoutBackgroundLayer layer = prLayoutBackgroundLayerDefault();
    layer.kind = PrLayoutImageKind_Gradient;
    layer.gradient = prLayoutGradientDefault();
    layer.gradient.space = PrColorSpace_Srgb;
    layer.gradient.stops = stops;
    layer.gradient.stopCount = count;
    return layer;
}

PrLayoutColorStop colorStop(PrColor color, PrLayoutLength position = prLayoutLengthAuto()) {
    return PrLayoutColorStop{.position = position, .color = prColor16FromColor(color)};
}

// Returns a box `width` by `height` with the background layers given.
PrLayoutNode backgroundBox(Fixture& f, PrLayoutNode parent, float width, float height,
        const PrLayoutBackgroundLayer* layers, uint32_t count, PrColor color = PrColor{}) {
    PrLayoutBoxStyle box = block();
    box.width = prLayoutLengthPx(width);
    box.height = prLayoutLengthPx(height);
    PrLayoutDecorationStyle decoration = background(color);
    decoration.backgroundLayers = prLayoutBackgroundIntern(f.tree, layers, count);
    return f.element(parent, box, &decoration);
}

// Returns an absolutely positioned box at `left` and `top`, `width` by `height` px.
PrLayoutBoxStyle placedAt(float left, float top, float width, float height) {
    PrLayoutBoxStyle box = block(height);
    box.position = PrLayoutPosition_Absolute;
    box.inset[PrRectSide_Left] = prLayoutLengthPx(left);
    box.inset[PrRectSide_Top] = prLayoutLengthPx(top);
    box.width = prLayoutLengthPx(width);
    return box;
}

// Renders the tree onto `width` by `height` RGBA pixels, at `ratio` pixels per px.
Array<uint8_t> renderAt(PrLayoutTree* tree, uint32_t width, uint32_t height, float ratio) {
    Painting painted = paintTree(tree);
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    PrDrawTransform scale{.affine = prDAffine2FromAffine2(prAffine2Scale(PrVec2{ratio, ratio}))};
    prDrawPushTransform(recorder, scale);
    prDrawEmbed(recorder, painted.picture, PrDVec2{0, 0});
    prDrawPop(recorder);
    Painting scaled(prDrawRecorderFinish(recorder));
    prDrawRecorderDestroy(recorder);
    Array<uint8_t> bytes(width * height * 4);
    PrPixels into{bytes.data(), size_t(width) * 4, {width, height}};
    REQUIRE(harnessRenderPicture(scaled.picture, into) == PrStatus_Ok);
    return bytes;
}

const char* const kBlack = "0 0 0 255";
const char* const kClear = "0 0 0 0";

// A text decoration that a picture draws: the y of its center line in the root's space, and whether the picture drew
// glyphs before it.
struct DrawnDecoration {
    double y;
    float length;
    float thickness;
    bool afterGlyphs;
};

// Appends the decorations that `picture` draws, including through the pictures it plays, and sets `glyphs` once it
// draws glyphs.
void appendDecorations(const PrDrawPicture* picture, bool& glyphs, Array<DrawnDecoration>& out) {
    harnessWalkPicture(picture, [&](PrDrawItem item, const PrDrawPlace& space) {
        if (prDrawItemKind(item) == PrDrawItemKind_Glyphs) {
            glyphs = true;
        } else if (prDrawItemKind(item) == PrDrawItemKind_Decoration) {
            const PrDrawDecoration& decoration = *prDrawItemDecoration(item);
            const PrDAffine2& t = space.transform;
            double y = t.b * double(decoration.origin.x) + t.d * double(decoration.origin.y) + t.f;
            out.push(DrawnDecoration{y, decoration.length, decoration.thickness, glyphs});
        }
    });
}

// An image of opaque red texels whose reads wait until the test completes them.
struct LaterImage {
    PrUVec2 extent{};
    Array<PrTextureRead*> waiting;

    static void read(void* PR_NULLABLE context, PrTextureRead* read) {
        static_cast<LaterImage*>(context)->waiting.push(read);
    }

    // Returns a source of `size` texels.
    const PrTextureSource* source(PrUVec2 size) {
        extent = size;
        PrTextureSourceDesc desc{
            .texture = prTextureDesc2d(PrGpuFormat_Rgba8, size, PrTextureAlpha_None),
            .read = read,
            .context = this,
        };
        return prTextureSourceCreate(&desc);
    }

    // Completes the reads that wait.
    void arrive() {
        Array<PrTextureRead*> reads = waiting;
        waiting.clear();
        const uint8_t red[4] = {255, 0, 0, 255};
        for (PrTextureRead* read : reads) {
            uint8_t* storage = prTextureReadStorage(read);
            for (uint32_t i = 0; i < extent.x * extent.y; ++i)
                prMemCopy(storage + size_t(i) * 4, red, 4);
            prTextureReadComplete(read, PrStatus_Ok);
        }
    }
};

// Paints the tree, from the texture cache that it has, and renders the paint onto `width` by `height` RGBA pixels.
Array<uint8_t> renderPaint(PrLayoutTree* tree, uint32_t width, uint32_t height) {
    Painting painted = paintTree(tree);
    Array<uint8_t> bytes(size_t(width) * height * 4);
    PrPixels into{bytes.data(), size_t(width) * 4, {width, height}};
    REQUIRE(harnessRenderPicture(painted.picture, into) == PrStatus_Ok);
    return bytes;
}

// Paints the tree and returns the ids of the pictures that the paint draws as image sources, in order.
Array<uint64_t> paintedSources(PrLayoutTree* tree) {
    Painting painted = paintTree(tree);
    Array<uint64_t> ids;
    harnessWalkPicture(painted.picture, [&](PrDrawItem item, const PrDrawPlace&) {
        if (prDrawItemKind(item) != PrDrawItemKind_Shape)
            return;
        const PrDrawBrush* brush = prDrawItemBrush(item);
        if (brush != nullptr && brush->kind == PrDrawBrushKind_Image &&
                brush->image.source.kind == PrDrawSourceKind_Picture)
            ids.push(prDrawPictureId(brush->image.source.picture));
    });
    return ids;
}

// A painter that fills what it is given with green at even revisions and blue at odd ones. It counts its calls and the
// references to its context, which it shares if `shares` is set. It draws an image from `cache` too if it has `image`,
// as an SVG's raster is drawn.
struct CountedPainter {
    uint32_t calls = 0;
    uint32_t references = 0;
    uint64_t revision = 0;
    PrTextureCache* PR_NULLABLE cache = nullptr;
    const PrTextureSource* PR_NULLABLE image = nullptr;

    PrLayoutPainter painter(bool shares, bool revised) {
        PrLayoutPainter p{};
        p.context = this;
        p.paint = [](void* PR_NULLABLE context, PrVec2 extent, PrDrawRecorder* recorder) {
            CountedPainter* c = static_cast<CountedPainter*>(context);
            ++c->calls;
            PrColor color = c->revision % 2 == 0 ? PrColor{0, 1, 0, 1} : PrColor{0, 0, 1, 1};
            prDrawShape(recorder, prDrawGeometryRect(PrRect{0, 0, extent.x, extent.y}), {.color = color});
            const PrTexture* texture = nullptr;
            if (c->image != nullptr)
                prDrawRealize(recorder, c->cache, c->image, prTextureCacheAskEncoded(0), &texture);
            prTextureRelease(texture);
        };
        if (shares) {
            p.retain = [](void* PR_NULLABLE context) { ++static_cast<CountedPainter*>(context)->references; };
            p.release = [](void* PR_NULLABLE context) { --static_cast<CountedPainter*>(context)->references; };
        }
        if (revised)
            p.revision = [](void* PR_NULLABLE context) { return static_cast<CountedPainter*>(context)->revision; };
        return p;
    }
};

// Returns a background layer that `painter` draws.
PrLayoutBackgroundLayer painterLayer(PrLayoutPainter painter) {
    PrLayoutBackgroundLayer layer = prLayoutBackgroundLayerDefault();
    layer.kind = PrLayoutImageKind_Painter;
    layer.painter = painter;
    return layer;
}

// Returns a scroll container 200px wide and 100px tall with `overflow` in both axes.
PrLayoutBoxStyle scroller(PrLayoutOverflow overflow) {
    PrLayoutBoxStyle box = block(100);
    box.width = prLayoutLengthPx(200);
    box.overflowX = overflow;
    box.overflowY = overflow;
    return box;
}

// Returns the width of `rect` in px.
float width(PrLayoutRect rect) {
    return prLayoutUnitToPx(rect.right - rect.left);
}

// Returns the scroll state of `node` as of the last layout.
PrLayoutScrollInfo scrollInfo(const Fixture& f, PrLayoutNode node) {
    PrLayoutScrollInfo info{};
    REQUIRE(prLayoutNodeScrollInfo(f.tree, node, &info));
    return info;
}

const PrLayoutColorStop kRedStops[] = {
    {.position = prLayoutLengthAuto(), .color = PR_COLOR16(1, 0, 0, 1)},
    {.position = prLayoutLengthAuto(), .color = PR_COLOR16(1, 0, 0, 1)},
};
const PrLayoutColorStop kWhiteStops[] = {
    {.position = prLayoutLengthAuto(), .color = PR_COLOR16(1, 1, 1, 1)},
    {.position = prLayoutLengthAuto(), .color = PR_COLOR16(1, 1, 1, 1)},
};

// Returns a layer that text clips, of a gradient of `stops` over the box's top `height` px, drawn once.
PrLayoutBackgroundLayer textBand(const PrLayoutColorStop (&stops)[2], float height) {
    PrLayoutBackgroundLayer layer = prLayoutBackgroundLayerDefault();
    layer.kind = PrLayoutImageKind_Gradient;
    layer.gradient = prLayoutGradientDefault();
    layer.gradient.stops = stops;
    layer.gradient.stopCount = 2;
    layer.repeatX = PrLayoutBackgroundRepeat_NoRepeat;
    layer.repeatY = PrLayoutBackgroundRepeat_NoRepeat;
    layer.sizeX = prLayoutLengthPercent(100);
    layer.sizeY = prLayoutLengthPx(height);
    layer.clip = PrLayoutBackgroundClip_Text;
    return layer;
}

// Returns a style of `box` with a blue background under `layers`, which text clips.
PrLayoutStyleIndex textClipped(Fixture& f, const PrLayoutBoxStyle& box, const PrLayoutBackgroundLayer* layers, uint32_t count) {
    PrLayoutStyle record = prLayoutStyleDefault();
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
    PrLayoutDecorationStyle clipped = prLayoutDecorationStyleDefault();
    clipped.background = prColor16FromColor(PrColor{0, 0, 1, 1});
    clipped.backgroundClip = PrLayoutBackgroundClip_Text;
    clipped.backgroundLayers = prLayoutBackgroundIntern(f.tree, layers, count);
    record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(f.tree, &clipped);
    return prLayoutStyleIntern(f.tree, &record);
}

// Returns a style of a block box whose text is `color`.
PrLayoutStyleIndex lineStyle(Fixture& f, PrColor16 color) {
    PrLayoutStyle record = prLayoutStyleDefault();
    PrLayoutBoxStyle box = block();
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
    PrLayoutColorStyle text = prLayoutColorStyleDefault();
    text.color = color;
    record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(f.tree, &text);
    return prLayoutStyleIntern(f.tree, &record);
}

// Adds `count` lines of transparent text to `parent`, and returns them.
Array<PrLayoutNode> addLines(Fixture& f, PrLayoutNode parent, uint32_t count) {
    Array<PrLayoutNode> lines;
    for (uint32_t i = 0; i < count; ++i) {
        lines.push(prLayoutNodeCreateElement(f.tree, parent, lineStyle(f, PR_COLOR16(0, 0, 0, 0))));
        f.text(lines.last(), "line");
    }
    return lines;
}

// Sets the text of `lines` to `color`.
void colorLines(Fixture& f, const Array<PrLayoutNode>& lines, PrColor16 color) {
    for (PrLayoutNode line : lines)
        prLayoutNodeSetStyle(f.tree, line, lineStyle(f, color));
}

// Red over the top half of a gradient's box and blue over the bottom half.
const PrLayoutColorStop kSplitStops[] = {
    {.position = prLayoutLengthPercent(50), .color = PR_COLOR16(1, 0, 0, 1)},
    {.position = prLayoutLengthPercent(50), .color = PR_COLOR16(0, 0, 1, 1)},
};

// Returns a style of `box` whose background is only `layer`, which text clips.
PrLayoutStyleIndex textFilled(Fixture& f, const PrLayoutBoxStyle& box, const PrLayoutBackgroundLayer& layer) {
    PrLayoutStyle record = prLayoutStyleDefault();
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
    PrLayoutDecorationStyle clipped = prLayoutDecorationStyleDefault();
    clipped.backgroundClip = PrLayoutBackgroundClip_Text;
    clipped.backgroundLayers = prLayoutBackgroundIntern(f.tree, &layer, 1);
    record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(f.tree, &clipped);
    return prLayoutStyleIntern(f.tree, &record);
}

// Returns true if the tree's painting masks a group.
bool masksGroup(PrLayoutTree* tree) {
    Painting painted = paintTree(tree);
    PrRawString dump = prDrawPictureDump(painted.picture);
    bool masks = prStringContains(prRawStringView(&dump), " mask");
    prRawStringReset(&dump);
    return masks;
}

// Checks that `clipped`, the box at the top left of `width` by `height` pixels with a background that text clips,
// covers the pixels that `plain` does, the same box with opaque text and no background, and that the text shows red
// above `split` and blue below, showing some of each that the split leaves room for.
void checkTextClipped(PrByteView clipped, PrByteView plain, uint32_t width, uint32_t height, uint32_t split) {
    uint32_t red = 0;
    uint32_t blue = 0;
    uint32_t uncovered = 0;
    uint32_t miscolored = 0;
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            const uint8_t* c = clipped.data + (size_t(y) * width + x) * 4;
            const uint8_t* p = plain.data + (size_t(y) * width + x) * 4;
            if (c[3] != p[3])
                ++uncovered;
            if (c[3] < 128)
                continue;
            // The pixels are premultiplied, so a channel compares with half the alpha.
            bool isRed = c[0] * 2 > c[3] && c[1] * 2 < c[3] && c[2] * 2 < c[3];
            bool isBlue = c[0] * 2 < c[3] && c[1] * 2 < c[3] && c[2] * 2 > c[3];
            red += isRed ? 1 : 0;
            blue += isBlue ? 1 : 0;
            if (!isRed && !isBlue)
                ++miscolored;
            else if (isRed != (y < split))
                ++miscolored;
        }
    }
    CHECK(uncovered == 0);
    CHECK(miscolored == 0);
    CHECK((red > 0) == (split > 0));
    CHECK((blue > 0) == (split < height));
}

// Returns a box out of flow at `left`, `top`, `size` pixels square, positioned as `position`.
PrLayoutBoxStyle placedSquare(PrLayoutPosition position, float left, float top, float size) {
    PrLayoutBoxStyle box = block(size);
    box.width = prLayoutLengthPx(size);
    box.position = position;
    box.inset[PrRectSide_Left] = prLayoutLengthPx(left);
    box.inset[PrRectSide_Top] = prLayoutLengthPx(top);
    return box;
}

// Returns the number of pictures that `items` embed, in any of their scopes, that hold borders alone, as a batch of
// outlines does.
uint32_t outlineBatches(PrDrawItems items) {
    uint32_t count = 0;
    for (PrDrawItem item : items) {
        if (prDrawItemIsScope(item)) {
            count += outlineBatches(prDrawItemChildren(item));
            continue;
        }
        if (prDrawItemKind(item) != PrDrawItemKind_Embed)
            continue;
        PrDrawItems inner = prDrawPictureItems(prDrawItemEmbed(item)->picture);
        bool borders = inner.begin() != inner.end();
        for (PrDrawItem drawn : inner)
            borders = borders && prDrawItemKind(drawn) == PrDrawItemKind_Border;
        count += borders ? 1 : outlineBatches(inner);
    }
    return count;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// The id of the scene that a compositor presents, whose offsets the tests take.
constexpr uint64_t kPresented = 0;

TEST_CASE("a node erased is named by nothing, even once another takes its place") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode erased = f.text(root, "erased");
    prLayoutTreeErase(f.tree, erased);
    CHECK_FALSE(prLayoutNodeIsValid(f.tree, erased));
    PrLayoutNode made = f.text(root, "made");
    CHECK(made != erased);
    CHECK(prLayoutNodeIsValid(f.tree, made));
    CHECK_FALSE(prLayoutNodeIsValid(f.tree, erased));
    CHECK_FALSE(prLayoutNodeIsValid(f.tree, kPrLayoutNodeNone));
    f.layout(px(100, 100));
    CHECK(prLayoutNodeBoxes(f.tree, erased, PrLayoutCoordinates_Layout, nullptr, 0) == 0);
}

TEST_CASE("nodes compare in preorder, an ancestor first, and nodes of separate trees compare equal") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode first = f.element(root, block());
    PrLayoutNode inner = f.text(first, "inner");
    PrLayoutNode second = f.text(root, "second");
    PrLayoutNode other = f.element(kPrLayoutNodeNone, block());
    CHECK(prLayoutNodeCompareOrder(f.tree, inner, second) < 0);
    CHECK(prLayoutNodeCompareOrder(f.tree, second, inner) > 0);
    CHECK(prLayoutNodeCompareOrder(f.tree, first, inner) < 0);
    CHECK(prLayoutNodeCompareOrder(f.tree, inner, root) > 0);
    CHECK(prLayoutNodeCompareOrder(f.tree, second, second) == 0);
    CHECK(prLayoutNodeCompareOrder(f.tree, other, second) == 0);
}

TEST_CASE("a node is found by its key, until the key moves or the node is erased") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode a = f.text(root, "a");
    PrLayoutNode b = f.text(root, "b");
    CHECK(prLayoutNodeFromKey(f.tree, 7) == kPrLayoutNodeNone);
    prLayoutNodeSetKey(f.tree, a, 7);
    prLayoutNodeSetKey(f.tree, b, 8);
    CHECK(prLayoutNodeFromKey(f.tree, 7) == a);
    CHECK(prLayoutNodeFromKey(f.tree, 8) == b);
    CHECK(prLayoutNodeFromKey(f.tree, 0) == kPrLayoutNodeNone);
    // A key the node gives up is free for another.
    prLayoutNodeSetKey(f.tree, a, 0);
    CHECK(prLayoutNodeFromKey(f.tree, 7) == kPrLayoutNodeNone);
    prLayoutNodeSetKey(f.tree, b, 7);
    CHECK(prLayoutNodeFromKey(f.tree, 7) == b);
    CHECK(prLayoutNodeFromKey(f.tree, 8) == kPrLayoutNodeNone);
    prLayoutTreeErase(f.tree, b);
    CHECK(prLayoutNodeFromKey(f.tree, 7) == kPrLayoutNodeNone);
}

TEST_CASE("a tree with no font and no shaper lays out boxes, and atomic inlines on lines of no strut") {
    PrLayoutTreeDesc desc{.font = nullptr, .shaper = nullptr, .targetPixelRatio = 1};
    PrLayoutTree* tree = prLayoutTreeCreate(&desc);
    CHECK(prLayoutTreeDefaultFont(tree) == nullptr);
    auto styled = [&](PrLayoutDisplay display, float width, float height) {
        PrLayoutBoxStyle box = prLayoutBoxStyleDefault();
        box.display = display;
        box.width = width < 0 ? prLayoutLengthAuto() : prLayoutLengthPx(width);
        box.height = height < 0 ? prLayoutLengthAuto() : prLayoutLengthPx(height);
        PrLayoutStyle style = prLayoutStyleDefault();
        style.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
        return prLayoutStyleIntern(tree, &style);
    };
    PrLayoutNode root = prLayoutNodeCreateElement(tree, kPrLayoutNodeNone, styled(PrLayoutDisplay_Block, -1, -1));
    prLayoutNodeCreateElement(tree, root, styled(PrLayoutDisplay_Block, -1, 10));
    PrLayoutNode line = prLayoutNodeCreateElement(tree, root, styled(PrLayoutDisplay_Block, -1, -1));
    PrLayoutNode atomic = prLayoutNodeCreateElement(tree, line, styled(PrLayoutDisplay_InlineBlock, 30, 20));
    PrLayoutNode image = prLayoutNodeCreateReplaced(tree, line, styled(PrLayoutDisplay_Inline, -1, -1));
    prLayoutNodeSetNaturalSize(tree, image, PrLayoutNaturalSize{prLayoutUnitFromPx(40), prLayoutUnitFromPx(15), 0});
    PrLayoutViewport viewport{.root = root, .extent = px(200, 100)};
    prLayoutTreeLayout(tree, &viewport, nullptr, 0);
    auto bounds = [&](PrLayoutNode node) { return prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Layout); };
    // The line is as tall as its tallest atomic inline, on a baseline with no strut, at their bottom margin edges.
    CHECK(prLayoutUnitToPx(bounds(line).top) == 10.0f);
    CHECK(prLayoutUnitToPx(bounds(line).bottom - bounds(line).top) == 20.0f);
    CHECK(prLayoutUnitToPx(bounds(image).bottom) == prLayoutUnitToPx(bounds(atomic).bottom));
    CHECK(prLayoutUnitToPx(bounds(image).left) == 30.0f);
    CHECK(verified(tree));
    prLayoutTreeDestroy(tree);
}

TEST_CASE("a scene's canvas is the root's background over the tree's canvas color, which the application may fill") {
    PrLayoutTreeDesc desc{.font = nullptr, .shaper = nullptr, .targetPixelRatio = 1};
    PrLayoutTree* tree = prLayoutTreeCreate(&desc);
    CHECK(prColorFromColor16(prLayoutTreeCanvasColor(tree)).a == 0.0f);
    PrLayoutBoxStyle box = prLayoutBoxStyleDefault();
    box.display = PrLayoutDisplay_Block;
    box.height = prLayoutLengthPx(10);
    PrLayoutDecorationStyle decoration = prLayoutDecorationStyleDefault();
    decoration.background = prColor16FromColor(PrColor{1, 0, 0, 0.5f});
    PrLayoutStyle style = prLayoutStyleDefault();
    style.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
    style.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(tree, &decoration);
    PrLayoutNode root = prLayoutNodeCreateElement(tree, kPrLayoutNodeNone, prLayoutStyleIntern(tree, &style));
    prLayoutTreeSetCanvasColor(tree, prColor16FromColor(PrColor{0, 0, 1, 1}));
    PrLayoutViewport viewport{.root = root, .extent = px(20, 20)};
    prLayoutTreeLayout(tree, &viewport, nullptr, 0);
    const PrLayoutScene* scene = prLayoutTreeScene(tree);
    // Half red over opaque blue, blended on encoded values.
    PrColor canvas = prColorFromColor16(prLayoutSceneCanvasColor(scene));
    CHECK(canvas.r == doctest::Approx(0.5).epsilon(0.01));
    CHECK(canvas.g == 0.0f);
    CHECK(canvas.b == doctest::Approx(0.5).epsilon(0.01));
    CHECK(canvas.a == 1.0f);
    // The canvas covers the viewport past the root's box. An application that filled it gets no fill from the player.
    auto pixel = [&](bool filled) {
        PrLayoutPlayer* player = prLayoutPlayerCreate();
        PrLayoutScenePlayOptions options = prLayoutScenePlayOptionsDefault();
        options.canvasFilled = filled;
        PrDrawPlay play = prLayoutScenePlay(scene, player, &options);
        Array<uint8_t> bytes(20 * 20 * 4);
        PrPixels into{bytes.data(), size_t(20) * 4, {20, 20}};
        REQUIRE(harnessRenderPlay(play, into) == PrStatus_Ok);
        prLayoutPlayerDestroy(player);
        const uint8_t* p = &bytes[(15 * 20 + 10) * 4];
        return Array<uint8_t>({p[0], p[1], p[2], p[3]});
    };
    Array<uint8_t> played = pixel(false);
    CHECK(played[3] == 255);
    CHECK(played[0] > 120);
    CHECK(played[2] > 120);
    CHECK(pixel(true)[3] == 0);
    prLayoutSceneRelease(scene);
    // A new canvas color makes a new scene.
    prLayoutTreeSetCanvasColor(tree, prColor16FromColor(PrColor{0, 0, 0, 0}));
    CHECK_FALSE(prLayoutTreeSceneIsCurrent(tree));
    scene = prLayoutTreeScene(tree);
    CHECK(prColorFromColor16(prLayoutSceneCanvasColor(scene)).a == doctest::Approx(0.5).epsilon(0.01));
    prLayoutSceneRelease(scene);
    prLayoutTreeDestroy(tree);
}

TEST_CASE("a box that covers the canvas paints its own background, which the canvas does not take") {
    Fixture f;
    PrLayoutDecorationStyle blue = prLayoutDecorationStyleDefault();
    blue.background = prColor16FromColor(PrColor{0, 0, 1, 1});
    PrLayoutDecorationStyle red = prLayoutDecorationStyleDefault();
    red.background = prColor16FromColor(PrColor{1, 0, 0, 1});
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block(20), &blue);
    f.element(root, block(20), &red);
    f.layout(px(20, 20));
    const PrLayoutScene* scene = prLayoutTreeScene(f.tree);
    PrColor canvas = prColorFromColor16(prLayoutSceneCanvasColor(scene));
    CHECK(canvas.r == 0.0f);
    CHECK(canvas.b == 1.0f);
    // Play the scene over a canvas that the application has filled. The child's background still paints.
    PrLayoutPlayer* player = prLayoutPlayerCreate();
    PrLayoutScenePlayOptions options = prLayoutScenePlayOptionsDefault();
    options.canvasFilled = true;
    PrDrawPlay play = prLayoutScenePlay(scene, player, &options);
    prLayoutSceneRelease(scene);
    Array<uint8_t> bytes(20 * 20 * 4);
    PrPixels into{bytes.data(), size_t(20) * 4, {20, 20}};
    REQUIRE(harnessRenderPlay(play, into) == PrStatus_Ok);
    prLayoutPlayerDestroy(player);
    CHECK(pixel(bytes, 20, 10, 15) == "255 0 0 255");
}

TEST_CASE("block boxes stack in the block axis and fill the inline axis") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode a = f.element(root, block(50));
    PrLayoutNode b = f.element(root, block(30));
    f.layout(px(200, 100));
    checkRect(f.bounds(root), 0, 0, 200, 80);
    checkRect(f.bounds(a), 0, 0, 200, 50);
    checkRect(f.bounds(b), 0, 50, 200, 80);
}

TEST_CASE("a given width leaves auto margins to share what is left") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle centered = block(10);
    centered.width = prLayoutLengthPx(100);
    centered.margin[PrRectSide_Left] = prLayoutLengthAuto();
    centered.margin[PrRectSide_Right] = prLayoutLengthAuto();
    PrLayoutNode c = f.element(root, centered);
    PrLayoutBoxStyle right = block(10);
    right.width = prLayoutLengthPercent(25);
    right.margin[PrRectSide_Left] = prLayoutLengthAuto();
    PrLayoutNode r = f.element(root, right);
    f.layout(px(400, 100));
    checkRect(f.bounds(c), 150, 0, 250, 10);
    checkRect(f.bounds(r), 300, 10, 400, 20);
}

TEST_CASE("box-sizing, padding, borders and limits size the border box") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle content = block(10);
    content.width = prLayoutLengthPx(100);
    content.padding[PrRectSide_Left] = prLayoutLengthPx(5);
    content.border[PrRectSide_Right] = px(3, 0).x;
    PrLayoutNode a = f.element(root, content);
    PrLayoutBoxStyle border = content;
    border.boxSizing = PrLayoutBoxSizing_BorderBox;
    PrLayoutNode b = f.element(root, border);
    PrLayoutBoxStyle limited = block(10);
    limited.maxWidth = prLayoutLengthPx(50);
    PrLayoutNode c = f.element(root, limited);
    PrLayoutBoxStyle least = block();
    least.minHeight = prLayoutLengthPx(7);
    PrLayoutNode d = f.element(root, least);
    f.layout(px(400, 100));
    checkRect(f.bounds(a), 0, 0, 108, 10);
    checkRect(f.bounds(b), 0, 10, 100, 20);
    checkRect(f.bounds(c), 0, 20, 50, 30);
    checkRect(f.bounds(d), 0, 30, 400, 37);
}

TEST_CASE("stretch fills the containing block less the margins, and behaves as auto where that is indefinite") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block(100));
    PrLayoutBoxStyle filled = block();
    filled.width = prLayoutLengthStretch();
    filled.height = prLayoutLengthStretch();
    filled.margin[PrRectSide_Left] = prLayoutLengthPx(10);
    filled.margin[PrRectSide_Right] = prLayoutLengthAuto();
    setMargins(filled, 5, 15);
    PrLayoutNode a = f.element(root, filled);
    f.layout(px(200, 300));
    // Auto margins count as zero, and the root's definite height is the space in the block axis.
    checkRect(f.bounds(a), 10, 5, 200, 85);

    // Under a parent whose height depends on its content, a stretch height is the content's height.
    PrLayoutNode parent = f.element(root, block());
    PrLayoutNode child = f.element(parent, filled);
    f.element(child, block(30));
    f.layout(px(200, 300));
    CHECK(f.bounds(child).bottom - f.bounds(child).top == 30.0f);

    // As a limit, stretch is the stretch-fit size.
    PrLayoutBoxStyle limited = block();
    limited.width = prLayoutLengthPx(500);
    limited.maxWidth = prLayoutLengthStretch();
    limited.height = prLayoutLengthPx(10);
    limited.minHeight = prLayoutLengthStretch();
    PrLayoutNode c = f.element(root, limited);
    f.layout(px(200, 300));
    CHECK(f.bounds(c).right - f.bounds(c).left == 200.0f);
    CHECK(f.bounds(c).bottom - f.bounds(c).top == 100.0f);
    CHECK(verified(f.tree));
}

TEST_CASE("adjoining margins collapse") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle first = block(10);
    setMargins(first, 0, 20);
    PrLayoutNode a = f.element(root, first);
    PrLayoutBoxStyle second = block(10);
    setMargins(second, 30, 0);
    PrLayoutNode b = f.element(root, second);

    // A parent with no border or padding shares its first child's margin, and an empty box's margins collapse through
    // it.
    PrLayoutBoxStyle parent = block();
    setMargins(parent, 5, 0);
    PrLayoutNode p = f.element(root, parent);
    PrLayoutBoxStyle empty = block();
    setMargins(empty, 15, 25);
    f.element(p, empty);
    PrLayoutBoxStyle child = block(10);
    setMargins(child, 10, 0);
    PrLayoutNode c = f.element(p, child);

    // A negative margin adds to the largest positive one it adjoins.
    PrLayoutBoxStyle negative = block(10);
    setMargins(negative, -10, 0);
    PrLayoutNode n = f.element(root, negative);
    f.layout(px(100, 100));
    checkRect(f.bounds(a), 0, 0, 100, 10);
    checkRect(f.bounds(b), 0, 40, 100, 50);
    checkRect(f.bounds(p), 0, 75, 100, 85);
    checkRect(f.bounds(c), 0, 75, 100, 85);
    checkRect(f.bounds(n), 0, 75, 100, 85);
}

TEST_CASE("a scroll container keeps its children's margins") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle clip = block();
    clip.overflowY = PrLayoutOverflow_Hidden;
    PrLayoutNode p = f.element(root, clip);
    PrLayoutBoxStyle child = block(10);
    setMargins(child, 10, 10);
    PrLayoutNode c = f.element(p, child);
    f.layout(px(100, 100));
    checkRect(f.bounds(p), 0, 0, 100, 30);
    checkRect(f.bounds(c), 0, 10, 100, 20);
}

TEST_CASE("overflow clip clips in its own axis, without scrolling, and passes margins through") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle clip = block(20);
    clip.width = prLayoutLengthPx(20);
    clip.overflowY = PrLayoutOverflow_Clip;
    PrLayoutNode box = f.element(root, clip);
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    PrLayoutBoxStyle child = block(40);
    child.width = prLayoutLengthPx(40);
    setMargins(child, 5, 0);
    PrLayoutNode inner = f.element(box, child, &red);
    f.layout(px(60, 60));
    CHECK(verified(f.tree));
    // The child's margin collapses through the box, which establishes no formatting context.
    checkRect(f.bounds(box), 0, 5, 20, 25);
    Array<uint8_t> pixels = render(f.tree, 60, 60);
    CHECK(pixel(pixels, 60, 30, 10) == "255 0 0 255");     // past it in the axis it does not clip
    CHECK(pixel(pixels, 60, 10, 30) == "0 0 0 0");         // past it in the axis it clips
    CHECK(f.hit(PrVec2{30, 10}) == inner);
    CHECK(f.hit(PrVec2{10, 30}) != inner);
    PrLayoutScrollInfo info{};
    REQUIRE(prLayoutNodeScrollInfo(f.tree, box, &info));
    CHECK(!info.scrollContainer);
}

TEST_CASE("a box that only clips scrolls by no offset, the tree's or a player's, and is no scroll container") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle scroller = block(20);
    scroller.width = prLayoutLengthPx(20);
    scroller.overflowX = PrLayoutOverflow_Hidden;
    scroller.overflowY = PrLayoutOverflow_Hidden;
    PrLayoutNode box = f.element(root, scroller);
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    PrLayoutNode top = f.element(box, block(20), &green);
    PrLayoutNode below = f.element(box, block(40), &red);
    f.layout(px(20, 40));

    // Scrolled while it is a scroll container, its content moves.
    prLayoutNodeSetScroll(f.tree, box, scrollPx(0, 20));
    CHECK(pixel(render(f.tree, 20, 40), 20, 10, 10) == "255 0 0 255");
    CHECK(f.hit(PrVec2{10, 10}) == below);

    // Once it only clips, the offset the tree keeps for it moves nothing, in painting or in hit testing.
    PrLayoutBoxStyle clip = scroller;
    clip.overflowX = PrLayoutOverflow_Clip;
    clip.overflowY = PrLayoutOverflow_Clip;
    prLayoutNodeSetStyle(f.tree, box, f.style(clip));
    f.layout(px(20, 40));
    Array<uint8_t> pixels = render(f.tree, 20, 40);
    CHECK(pixel(pixels, 20, 10, 10) == "0 255 0 255");
    CHECK(pixel(pixels, 20, 10, 30) == "0 0 0 0");
    CHECK(f.hit(PrVec2{10, 10}) == top);
    CHECK(f.hit(PrVec2{10, 30}) != below);
    CHECK(f.bounds(top).top == 0.0f);
    CHECK(verified(f.tree));

    // A new offset moves nothing either, and the scene names no scroll container for it.
    prLayoutNodeSetScroll(f.tree, box, scrollPx(0, 20));
    CHECK(pixel(render(f.tree, 20, 40), 20, 10, 10) == "0 255 0 255");
    PrLayoutScrollInfo info{};
    REQUIRE(prLayoutNodeScrollInfo(f.tree, box, &info));
    CHECK(!info.scrollContainer);
    const PrLayoutScene* scene = prLayoutTreeScene(f.tree);
    CHECK(!prLayoutSceneHasScroll(scene, box));

    // A player's offset for it moves nothing.
    PrLayoutSceneScroll offset{box, scrollPx(0, 20)};
    PrLayoutPlayer* player = prLayoutPlayerCreate();
    PrLayoutScenePlayOptions options = prLayoutScenePlayOptionsDefault();
    options.scrolls = &offset;
    options.scrollCount = 1;
    PrDrawPlay play = prLayoutScenePlay(scene, player, &options);
    Array<uint8_t> played(20 * 40 * 4);
    PrPixels into{played.data(), size_t(20) * 4, {20, 40}};
    REQUIRE(harnessRenderPlay(play, into) == PrStatus_Ok);
    prLayoutPlayerDestroy(player);
    prLayoutSceneRelease(scene);
    CHECK(pixel(played, 20, 10, 10) == "0 255 0 255");
    CHECK(pixel(played, 20, 10, 30) == "0 0 0 0");
}

TEST_CASE("a scroll container clips both axes, whatever overflow it has in the other") {
    const bool verticals[] = {true, false};
    for (bool vertical : verticals) {
        CAPTURE(vertical);
        Fixture f;
        PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
        PrLayoutBoxStyle parent = block(20);
        parent.width = prLayoutLengthPx(20);
        if (vertical)
            parent.overflowY = PrLayoutOverflow_Hidden;
        else
            parent.overflowX = PrLayoutOverflow_Hidden;
        PrLayoutNode box = f.element(root, parent);
        PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
        PrLayoutBoxStyle child = block(40);
        child.width = prLayoutLengthPx(40);
        PrLayoutNode inner = f.element(box, child, &red);
        f.layout(px(60, 60));
        CHECK(verified(f.tree));
        Array<uint8_t> pixels = render(f.tree, 60, 60);
        CHECK(pixel(pixels, 60, 30, 10) == "0 0 0 0");
        CHECK(pixel(pixels, 60, 10, 30) == "0 0 0 0");
        CHECK(pixel(pixels, 60, 10, 10) == "255 0 0 255");
        CHECK(f.hit(PrVec2{30, 10}) != inner);
        CHECK(f.hit(PrVec2{10, 30}) != inner);
        CHECK(f.hit(PrVec2{10, 10}) == inner);
    }
}

TEST_CASE("text in a tree with no fonts is set in no face, and takes no room") {
    PrLayoutTreeDesc desc{.targetPixelRatio = 1};
    PrLayoutTree* tree = prLayoutTreeCreate(&desc);
    PrLayoutBoxStyle box = prLayoutBoxStyleDefault();
    box.display = PrLayoutDisplay_Block;
    PrLayoutStyle record = prLayoutStyleDefault();
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
    PrLayoutNode root = prLayoutNodeCreateElement(tree, kPrLayoutNodeNone, prLayoutStyleIntern(tree, &record));
    PrLayoutNode text = prLayoutNodeCreateText(tree, root, "no face sets this");
    PrLayoutViewport viewport{.root = root, .extent = px(200, 100)};
    prLayoutTreeLayout(tree, &viewport, nullptr, 0);
    CHECK(verified(tree));
    PrLayoutRect bounds = prLayoutNodeBounds(tree, text, PrLayoutCoordinates_Layout);
    CHECK(bounds.right.raw - bounds.left.raw == 0);
    prLayoutTreeDestroy(tree);
}

TEST_CASE("a box shows where the boxes that clip it and the viewport leave it, and not when scrolled away") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    // A scroll container 40 high holds children 30 high: the first shows, the second shows in part, and the fourth not
    // at all, until the container scrolls to it.
    PrLayoutBoxStyle port = block(40);
    port.width = prLayoutLengthPx(50);
    port.overflowY = PrLayoutOverflow_Scroll;
    PrLayoutNode view = f.element(root, port);
    PrLayoutNode rows[4];
    for (PrLayoutNode& row : rows)
        row = f.element(view, block(30));
    // A box past the viewport's bottom does not show.
    f.element(root, block(30));
    PrLayoutNode below = f.element(root, block(30));
    f.layout(px(60, 60));
    CHECK(verified(f.tree));
    auto shown = [&](PrLayoutNode node) { return prLayoutRectToPx(prLayoutNodeShownBounds(f.tree, node)); };
    CHECK(shown(rows[0]).bottom == 30.0f);
    CHECK(shown(rows[1]).top == 30.0f);
    CHECK(shown(rows[1]).bottom == 40.0f);
    CHECK(shown(rows[3]).bottom == 0.0f);
    CHECK(shown(below).bottom == 0.0f);
    prLayoutNodeSetScroll(f.tree, view, scrollPx(0, 80));
    f.layout(px(60, 60));
    CHECK(shown(rows[0]).bottom == 0.0f);
    CHECK(shown(rows[3]).top == 10.0f);
    CHECK(shown(rows[3]).bottom == 40.0f);
}

TEST_CASE("a change to what a box paints inside an inline box with effects records its block again") {
    // An inline box paints on its lines, whatever its effects, and so does every box inside it, which inline layout
    // also treats as an inline box. Neither has a layer of its own.
    const bool nesteds[] = {false, true};
    for (bool nested : nesteds) {
        CAPTURE(nested);
        Fixture f;
        PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
        PrLayoutNode paragraph = f.element(root, block());
        PrLayoutEffectStyle faded = prLayoutEffectStyleDefault();
        faded.opacity = 0.5f;
        PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
        PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
        PrLayoutNode changed = kPrLayoutNodeNone;
        if (nested) {
            PrLayoutNode span = f.element(paragraph, inlineBox());
            PrLayoutNode layered = f.element(span, block(), nullptr, &faded);
            changed = f.element(layered, block(10), &red);
        } else {
            changed = f.element(paragraph, inlineBox(), &red, &faded);
            f.text(changed, "text");
        }
        f.layout(px(100, 100));
        prLayoutSceneRelease(prLayoutTreeScene(f.tree));
        uint32_t restyled = nested ? f.style(block(10), &green) : f.style(inlineBox(), &green, &faded);
        prLayoutNodeSetStyle(f.tree, changed, restyled);
        f.layout(px(100, 100));
        prLayoutSceneRelease(prLayoutTreeScene(f.tree));
        CHECK(verified(f.tree));
    }
}

TEST_CASE("display none generates no box, and relative positioning moves one") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle none = block(10);
    none.display = PrLayoutDisplay_None;
    PrLayoutNode gone = f.element(root, none);
    PrLayoutBoxStyle moved = block(10);
    moved.position = PrLayoutPosition_Relative;
    moved.inset[PrRectSide_Left] = prLayoutLengthPx(5);
    moved.inset[PrRectSide_Bottom] = prLayoutLengthPx(3);
    PrLayoutNode m = f.element(root, moved);
    PrLayoutNode after = f.element(root, block(10));
    f.layout(px(100, 100));
    CHECK(prLayoutNodeBoxes(f.tree, gone, PrLayoutCoordinates_Viewport, nullptr, 0) == 0);
    checkRect(f.bounds(m), 5, -3, 105, 7);
    checkRect(f.bounds(after), 0, 10, 100, 20);
}

TEST_CASE("text is set on lines of the line height, and breaks between words") {
    Fixture f;
    PrLayoutFontStyle font = prLayoutFontStyleDefault();
    font.font = textFontOf(20);
    font.lineHeight = prLayoutLineHeightPx(30);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block(), nullptr, nullptr, &font);
    PrLayoutNode text = f.text(root, "  hello   world  ");
    f.layout(px(1000, 100));
    PrRect one = f.bounds(text);
    CHECK(double(f.bounds(root).bottom) == doctest::Approx(30.0));
    CHECK(double(one.left) == doctest::Approx(0.0));
    float width = one.right - one.left;
    CHECK(width > 80.0f);
    CHECK(width < 160.0f);

    // Narrower than the two words, the text takes two lines.
    f.layout(px(width * 0.75f, 100));
    CHECK(double(f.bounds(root).bottom) == doctest::Approx(60.0));
    PrLayoutRect lines[4];
    CHECK(prLayoutNodeBoxes(f.tree, text, PrLayoutCoordinates_Viewport, lines, 4) == 2);
    CHECK(prLayoutUnitToPx(lines[0].left) == 0.0f);
    CHECK(prLayoutUnitToPx(lines[1].left) == 0.0f);
    CHECK(prLayoutUnitToPx(lines[1].top) > prLayoutUnitToPx(lines[0].top) + 25.0f);
}

TEST_CASE("a line height below the font's content area makes lines that tall") {
    Fixture f;
    PrLayoutFontStyle font = prLayoutFontStyleDefault();
    font.font = textFontOf(20);
    font.lineHeight = prLayoutLineHeightPx(4);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block(), nullptr, nullptr, &font);
    f.text(root, "short");
    f.layout(px(1000, 100));
    // The strut's leading is negative, and one of its sides reaches less than nothing past the baseline.
    CHECK(double(f.bounds(root).bottom) == doctest::Approx(4.0));
    CHECK(verified(f.tree));
}

TEST_CASE("inline-level siblings of block boxes are wrapped in anonymous blocks") {
    Fixture f;
    PrLayoutFontStyle font = prLayoutFontStyleDefault();
    font.lineHeight = prLayoutLineHeightPx(20);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block(), nullptr, nullptr, &font);
    PrLayoutNode before = f.text(root, "before");
    PrLayoutNode middle = f.element(root, block(10));
    f.text(root, "   ");
    PrLayoutNode last = f.element(root, block(10));
    f.layout(px(300, 100));
    CHECK(f.bounds(before).top >= 0.0f);
    checkRect(f.bounds(middle), 0, 20, 300, 30);
    // White space alone makes no line.
    checkRect(f.bounds(last), 0, 30, 300, 40);
}

TEST_CASE("an inline box's edges take room on the line") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode plain = f.text(root, "ab");
    PrLayoutBoxStyle padded = inlineBox();
    padded.padding[PrRectSide_Left] = prLayoutLengthPx(10);
    padded.margin[PrRectSide_Left] = prLayoutLengthPx(4);
    padded.border[PrRectSide_Right] = px(2, 0).x;
    PrLayoutNode span = f.element(root, padded);
    PrLayoutNode inside = f.text(span, "cd");
    f.layout(px(300, 100));
    PrRect a = f.bounds(plain);
    PrRect s = f.bounds(span);
    PrRect i = f.bounds(inside);
    CHECK(double(s.left) == doctest::Approx(double(a.right + 4)));
    CHECK(double(i.left) == doctest::Approx(double(s.left + 10)));
    CHECK(double(s.right) == doctest::Approx(double(i.right + 2)));
}

TEST_CASE("hit testing finds what is painted on top") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode a = f.element(root, block(50));
    PrLayoutBoxStyle lifted = block(50);
    lifted.position = PrLayoutPosition_Relative;
    lifted.inset[PrRectSide_Top] = prLayoutLengthPx(-25);
    PrLayoutNode b = f.element(root, lifted);
    PrLayoutNode c = f.element(root, block(50));
    f.layout(px(100, 200));
    CHECK(f.hit(PrVec2{10, 10}) == a);
    // The positioned box paints over the box it overlaps, which follows it in the tree.
    CHECK(f.hit(PrVec2{10, 30}) == b);
    CHECK(f.hit(PrVec2{10, 90}) == root);
    CHECK(f.hit(PrVec2{10, 140}) == c);
    CHECK(f.hit(PrVec2{10, 190}) == kPrLayoutNodeNone);
}

TEST_CASE("a transform moves a box's geometry and hit testing") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle box = block(20);
    box.width = prLayoutLengthPx(20);
    PrLayoutEffectStyle effects = prLayoutEffectStyleDefault();
    effects.transform = prLayoutTransformFromAffine2(prAffine2Scale(PrVec2{2, 2}));
    PrLayoutNode scaled = f.element(root, box, nullptr, &effects);
    f.layout(px(100, 100));
    checkRect(f.bounds(scaled), -10, -10, 30, 30);
    CHECK(f.hit(PrVec2{25, 25}) == scaled);
}

TEST_CASE("a transform resolves its percentages and origin against its reference box") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle box = block(20);
    box.width = prLayoutLengthPx(40);
    PrLayoutTransformList half{};
    half.count = 1;
    half.functions[0].kind = PrLayoutTransformKind_Translate;
    half.functions[0].values[3] = 0.5f;
    PrLayoutEffectStyle effects = prLayoutEffectStyleDefault();
    effects.transform = prLayoutTransformListTransform(&half);
    PrLayoutNode moved = f.element(root, box, nullptr, &effects);
    // With the content box as the reference box, the percentage and the origin are of the content box.
    PrLayoutBoxStyle padded = box;
    padded.padding[PrRectSide_Left] = prLayoutLengthPx(10);
    PrLayoutEffectStyle content = prLayoutEffectStyleDefault();
    content.transformBox = PrLayoutTransformBox_ContentBox;
    content.transform = prLayoutTransformListTransform(&half);
    PrLayoutNode inContent = f.element(root, padded, nullptr, &content);
    content.transform = prLayoutTransformFromAffine2(prAffine2Scale(PrVec2{2, 1}));
    PrLayoutNode scaled = f.element(root, padded, nullptr, &content);
    f.layout(px(100, 100));
    checkRect(f.bounds(moved), 20, 0, 60, 20);
    checkRect(f.bounds(inContent), 20, 20, 70, 40);
    // The content box spans 10 to 50, so the border box scales about 30.
    checkRect(f.bounds(scaled), -30, 40, 70, 60);
}

TEST_CASE("a 3D transform that is affine on the box's plane paints and maps flat") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle box = block(20);
    box.width = prLayoutLengthPx(40);
    // rotateY(60deg) maps the plane affinely: it halves x about the origin.
    PrLayoutEffectStyle effects = prLayoutEffectStyleDefault();
    effects.transform = turned(1.0471976f);
    PrLayoutNode flat = f.element(root, box, nullptr, &effects);
    f.layout(px(100, 100));
    checkRect(f.bounds(flat), 10, 0, 30, 20);
    CHECK(projectedGroups(f.tree) == 0);
}

TEST_CASE("a parent's perspective projects a child's 3D transform, which paints as a projected group") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutEffectStyle near = perspective(40);
    PrLayoutNode parent = f.element(root, perspectiveBox(), nullptr, &near);
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    PrLayoutEffectStyle card = prLayoutEffectStyleDefault();
    card.transform = turned(0.5235988f);
    PrLayoutNode child = f.element(parent, square(), &red, &card);
    f.layout(px(40, 40));
    // At 30deg, the left edge comes toward the eye at w = 0.75 and the right edge goes away at w = 1.25, about the
    // perspective origin at the parent's center.
    PrRect bounds = f.bounds(child);
    CHECK(double(bounds.left) == doctest::Approx(20 - 17.3205 / 0.75).epsilon(0.01));
    CHECK(double(bounds.right) == doctest::Approx(20 + 17.3205 / 1.25).epsilon(0.01));
    CHECK(double(bounds.top) == doctest::Approx(20 - 20 / 0.75).epsilon(0.01));
    CHECK(projectedGroups(f.tree) == 1);
    Array<uint8_t> pixels = render(f.tree, 40, 40);
    CHECK(pixel(pixels, 40, 2, 1) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 2, 20) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 36, 20) == "0 0 0 0");
    // Above the far side's top edge, which slopes past the pixel, as little as the edge's antialiasing covers.
    CHECK(pixels[(2 * 40 + 30) * 4 + 3] < 16);
    // Hit testing follows the projection: the far side is not hit where it no longer reaches.
    CHECK(f.hit(PrVec2{30, 20}) == child);
    CHECK(f.hit(PrVec2{36, 20}) == parent);
    // Without the perspective, the turn is affine and covers x up to 37.3.
    prLayoutNodeSetStyle(f.tree, parent, f.style(perspectiveBox()));
    f.layout(px(40, 40));
    CHECK(projectedGroups(f.tree) == 0);
    CHECK(pixel(render(f.tree, 40, 40), 40, 36, 20) == "255 0 0 255");
}

TEST_CASE("a perspective applies to a box's children, not to their descendants, about its perspective origin") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutEffectStyle near = perspective(40);
    PrLayoutNode parent = f.element(root, perspectiveBox(), nullptr, &near);
    PrLayoutEffectStyle back = prLayoutEffectStyleDefault();
    back.transform = translatedZ(-40);
    // A box 40px behind the plane, at a perspective of 40px, is half its size about the perspective origin.
    PrLayoutNode child = f.element(parent, square(), nullptr, &back);
    PrLayoutNode middle = f.element(parent, square());
    PrLayoutNode grandchild = f.element(middle, square(), nullptr, &back);
    f.layout(px(100, 100));
    checkRect(f.bounds(child), 10, 10, 30, 30);
    checkRect(f.bounds(grandchild), 0, 40, 40, 80);
    // The origin at the parent's top left halves the box toward that corner.
    near.perspectiveOriginX = prLayoutLengthPercent(0);
    near.perspectiveOriginY = prLayoutLengthPercent(0);
    prLayoutNodeSetStyle(f.tree, parent, f.style(perspectiveBox(), nullptr, &near));
    f.layout(px(100, 100));
    checkRect(f.bounds(child), 0, 0, 20, 20);
}

TEST_CASE("a box that shows the back that it hides is neither painted nor hit") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutEffectStyle near = perspective(100);
    PrLayoutNode parent = f.element(root, perspectiveBox(), nullptr, &near);
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    PrLayoutEffectStyle flipped = prLayoutEffectStyleDefault();
    flipped.transform = turned(3.1415927f);
    PrLayoutNode card = f.element(parent, square(), &red, &flipped);
    f.layout(px(40, 40));
    // A visible back face shows the card mirrored.
    CHECK(pixel(render(f.tree, 40, 40), 40, 20, 20) == "255 0 0 255");
    CHECK(f.hit(PrVec2{20, 20}) == card);
    flipped.backfaceHidden = true;
    prLayoutNodeSetStyle(f.tree, card, f.style(square(), &red, &flipped));
    f.layout(px(40, 40));
    CHECK(pixel(render(f.tree, 40, 40), 40, 20, 20) == "0 0 0 0");
    CHECK(f.hit(PrVec2{20, 20}) == parent);
    // A mirror in the plane shows the front, and paints.
    flipped.transform = prLayoutTransformFromAffine2(prAffine2Scale(PrVec2{-1, 1}));
    prLayoutNodeSetStyle(f.tree, card, f.style(square(), &red, &flipped));
    f.layout(px(40, 40));
    CHECK(pixel(render(f.tree, 40, 40), 40, 20, 20) == "255 0 0 255");
    CHECK(f.hit(PrVec2{20, 20}) == card);
}

TEST_CASE("a projected plane inside another flattens into the outer plane") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutEffectStyle near = perspective(40);
    PrLayoutNode parent = f.element(root, perspectiveBox(), nullptr, &near);
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    PrLayoutEffectStyle outer = perspective(40);
    outer.transform = turned(0.5235988f);
    PrLayoutNode card = f.element(parent, perspectiveBox(), &red, &outer);
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    PrLayoutBoxStyle small = block(20);
    small.width = prLayoutLengthPx(20);
    small.margin[PrRectSide_Left] = prLayoutLengthPx(10);
    small.margin[PrRectSide_Top] = prLayoutLengthPx(10);
    PrLayoutEffectStyle inner = prLayoutEffectStyleDefault();
    inner.transform = turned(0.5235988f, true);
    f.element(card, small, &green, &inner);
    f.layout(px(40, 40));
    CHECK(projectedGroups(f.tree) == 2);
    // The centers of both planes stay at the parent's center, and the outer plane's near side stays red.
    Array<uint8_t> pixels = render(f.tree, 40, 40);
    CHECK(pixel(pixels, 40, 20, 20) == "0 255 0 255");
    CHECK(pixel(pixels, 40, 3, 20) == "255 0 0 255");
}

TEST_CASE("a box partly behind the eye has bounds cut where drawing cuts it, and is hit where it lands") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutEffectStyle near = perspective(10);
    PrLayoutNode parent = f.element(root, perspectiveBox(), nullptr, &near);
    // At 45deg and a perspective of 10px, w runs from 1 - 1.414 at the left edge to 1 + 1.414 at the right edge, so the
    // left part of the card is behind the eye.
    PrLayoutEffectStyle card = prLayoutEffectStyleDefault();
    card.transform = turned(0.7853982f);
    PrLayoutNode child = f.element(parent, square(), nullptr, &card);
    f.layout(px(40, 40));
    PrRect bounds = f.bounds(child);
    // The right edge is at 20 + 14.142 / 2.414. The cut toward the eye reaches far, but not to the unbounded rectangle.
    CHECK(double(bounds.right) == doctest::Approx(20 + 14.1421 / 2.4142).epsilon(0.01));
    CHECK(bounds.left < -1000.0f);
    CHECK(bounds.left > -1e6f);
    // The right half of the card lands where it is drawn, and maps back into the card's plane.
    CHECK(f.hit(PrVec2{24, 20}) == child);
    PrLayoutVec local{};
    REQUIRE(prLayoutNodeLocalPoint(f.tree, child, prLayoutVecFromPx(PrVec2{24, 20}), &local));
    // 4px right of the center, x cos(45deg) / (1 + x sin(45deg) / 10) = 4 gives x = 9.43.
    CHECK(double(prLayoutUnitToPx(local.x)) == doctest::Approx(20 + 9.4281).epsilon(0.01));
    CHECK(double(prLayoutUnitToPx(local.y)) == doctest::Approx(20).epsilon(0.01));
    // A card wholly behind the eye has empty bounds, is not hit, and no point reaches its plane.
    card.transform = translatedZ(20);
    prLayoutNodeSetStyle(f.tree, child, f.style(square(), nullptr, &card));
    f.layout(px(40, 40));
    checkRect(f.bounds(child), 0, 0, 0, 0);
    CHECK(f.hit(PrVec2{20, 20}) == parent);
    CHECK(!prLayoutNodeLocalPoint(f.tree, child, prLayoutVecFromPx(PrVec2{20, 20}), &local));
}

TEST_CASE("a viewport point maps into a box's own coordinates through transforms and projections") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutEffectStyle near = perspective(40);
    PrLayoutNode parent = f.element(root, perspectiveBox(), nullptr, &near);
    PrLayoutEffectStyle card = prLayoutEffectStyleDefault();
    card.transform = turned(0.5235988f);
    PrLayoutNode child = f.element(parent, square(), nullptr, &card);
    PrLayoutBoxStyle box = block(20);
    box.width = prLayoutLengthPx(20);
    PrLayoutEffectStyle scaled = prLayoutEffectStyleDefault();
    scaled.transform = prLayoutTransformFromAffine2(prAffine2Scale(PrVec2{2, 2}));
    PrLayoutNode flat = f.element(root, box, nullptr, &scaled);
    f.layout(px(100, 100));
    // The point 10px from the card's left edge, on its middle line, comes toward the eye to w = 0.875 and lands at x =
    // 20 - 8.660 / 0.875.
    PrLayoutVec local{};
    REQUIRE(prLayoutNodeLocalPoint(f.tree, child, prLayoutVecFromPx(PrVec2{20 - 8.6603f / 0.875f, 20}), &local));
    CHECK(double(prLayoutUnitToPx(local.x)) == doctest::Approx(10).epsilon(0.01));
    CHECK(double(prLayoutUnitToPx(local.y)) == doctest::Approx(20).epsilon(0.01));
    // The flat box is 40px down and scaled twice about its center (10, 50).
    REQUIRE(prLayoutNodeLocalPoint(f.tree, flat, prLayoutVecFromPx(PrVec2{25, 45}), &local));
    CHECK(prLayoutUnitToPx(local.x) == 17.5f);
    CHECK(prLayoutUnitToPx(local.y) == 7.5f);
    // A node with no box maps nowhere.
    CHECK(!prLayoutNodeLocalPoint(f.tree, kPrLayoutNodeNone, prLayoutVecFromPx(PrVec2{0, 0}), &local));
}

TEST_CASE("a point on the edge of a transformed box maps onto that edge") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle box = block(10);
    box.width = prLayoutLengthPx(10);
    // Scaled to a fifth about its center, the box covers 4 to 6, and 6 is past its bottom edge.
    PrLayoutEffectStyle effects = prLayoutEffectStyleDefault();
    effects.transform = prLayoutTransformFromAffine2(prAffine2Scale(PrVec2{0.2f, 0.2f}));
    PrLayoutNode small = f.element(root, box, nullptr, &effects);
    f.layout(px(100, 100));
    CHECK(f.hit(PrVec2{5, 5.9f}) == small);
    CHECK(f.hit(PrVec2{5, 6}) != small);
}

TEST_CASE("a compositor's 3D transform plays through its layer's projection, with the parent's perspective") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutEffectStyle near = perspective(40);
    PrLayoutNode parent = f.element(root, perspectiveBox(), nullptr, &near);
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    PrLayoutEffectStyle animated = prLayoutEffectStyleDefault();
    animated.layer = true;
    PrLayoutNode card = f.element(parent, square(), &red, &animated);
    f.layout(px(40, 40));
    const PrLayoutScene* scene = prLayoutTreeScene(f.tree);
    PrLayoutSceneEffect effect{};
    effect.node = card;
    effect.flags = PrLayoutSceneEffectFlag_Transform;
    effect.opacity = 1;
    PrLayoutTransform turn = turned(0.5235988f);
    effect.transform = prLayoutTransformResolve(&turn, PrVec2{40, 40});
    PrLayoutScenePlayOptions options = prLayoutScenePlayOptionsDefault();
    options.effects = &effect;
    options.effectCount = 1;
    PrLayoutPlayer* player = prLayoutPlayerCreate();
    PrDrawPlay play = prLayoutScenePlay(scene, player, &options);
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    prDrawPlayRecord(recorder, &play);
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    PrRawString dump = prDrawPictureDump(picture);
    PrStringView text = prRawStringView(&dump);
    CHECK(prStringContains(text, " projection"));
    prRawStringReset(&dump);
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
    prLayoutPlayerDestroy(player);
    prLayoutSceneRelease(scene);
}

TEST_CASE("hit testing follows a transform that changes without a layout") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle box = block(20);
    box.width = prLayoutLengthPx(20);
    // The first hit test caches the wrapper's area, and the transform reaches past it.
    PrLayoutNode wrapper = f.element(root, box);
    PrLayoutNode moved = f.element(wrapper, box);
    f.layout(px(100, 100));
    CHECK(f.hit(PrVec2{45, 10}) != moved);
    CHECK(f.hit(PrVec2{10, 10}) == moved);
    PrLayoutEffectStyle effects = prLayoutEffectStyleDefault();
    effects.transform = prLayoutTransformFromAffine2(prAffine2Translate(PrVec2{40, 0}));
    prLayoutNodeSetStyle(f.tree, moved, f.style(box, nullptr, &effects));
    f.layout(px(100, 100));
    CHECK(f.hit(PrVec2{45, 10}) == moved);
    CHECK(f.hit(PrVec2{10, 10}) != moved);
}

TEST_CASE("a play gives a layer its transform and projection, so a change of them records nothing") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutEffectStyle near = perspective(40);
    PrLayoutNode parent = f.element(root, perspectiveBox(), nullptr, &near);
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    PrLayoutEffectStyle card = prLayoutEffectStyleDefault();
    card.transform = prLayoutTransformFromAffine2(prAffine2Translate(PrVec2{10, 0}));
    PrLayoutNode child = f.element(parent, square(), &red, &card);
    auto paint = [&]() {
        f.layout(px(40, 40));
        Array<uint8_t> pixels = render(f.tree, 40, 40);
        CHECK(verified(f.tree));
        return pixels;
    };
    Array<uint8_t> pixels = paint();
    CHECK(pixel(pixels, 40, 5, 20) == "0 0 0 0");
    CHECK(pixel(pixels, 40, 15, 20) == "255 0 0 255");

    // Another translation, a turn that the parent's perspective projects, and a translation again each record nothing.
    card.transform = prLayoutTransformFromAffine2(prAffine2Translate(PrVec2{-20, 0}));
    prLayoutNodeSetStyle(f.tree, child, f.style(square(), &red, &card));
    pixels = paint();
    CHECK(prLayoutTreeStats(f.tree).layersRecorded == 0);
    CHECK(pixel(pixels, 40, 15, 20) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 25, 20) == "0 0 0 0");
    card.transform = turned(0.5235988f);
    prLayoutNodeSetStyle(f.tree, child, f.style(square(), &red, &card));
    pixels = paint();
    CHECK(prLayoutTreeStats(f.tree).layersRecorded == 0);
    CHECK(projectedGroups(f.tree) == 1);
    CHECK(pixel(pixels, 40, 2, 20) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 36, 20) == "0 0 0 0");
    card.transform = prLayoutTransformFromAffine2(prAffine2Translate(PrVec2{0, 10}));
    prLayoutNodeSetStyle(f.tree, child, f.style(square(), &red, &card));
    pixels = paint();
    CHECK(prLayoutTreeStats(f.tree).layersRecorded == 0);
    CHECK(projectedGroups(f.tree) == 0);
    CHECK(pixel(pixels, 40, 36, 5) == "0 0 0 0");
    CHECK(pixel(pixels, 40, 36, 15) == "255 0 0 255");

    // A change of the parent's perspective records nothing either.
    card.transform = turned(0.5235988f);
    prLayoutNodeSetStyle(f.tree, child, f.style(square(), &red, &card));
    paint();
    PrLayoutEffectStyle far = perspective(400);
    prLayoutNodeSetStyle(f.tree, parent, f.style(perspectiveBox(), nullptr, &far));
    paint();
    CHECK(prLayoutTreeStats(f.tree).layersRecorded == 0);
}

TEST_CASE("painting draws the canvas, backgrounds, borders and opacity") {
    Fixture f;
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block(), &red);
    PrLayoutDecorationStyle blue = background(PrColor{0, 0, 1, 1});
    PrLayoutBoxStyle bordered = block(20);
    bordered.width = prLayoutLengthPx(20);
    bordered.border[PrRectSide_Top] = px(4, 0).x;
    blue.borderStyle[PrRectSide_Top] = PrDrawBorderStyle_Solid;
    blue.borderColor[PrRectSide_Top] = PR_COLOR16(0, 1, 0, 1);
    f.element(root, bordered, &blue);
    PrLayoutDecorationStyle white = background(PrColor{1, 1, 1, 1});
    PrLayoutEffectStyle half = prLayoutEffectStyleDefault();
    half.opacity = 0.5f;
    f.element(root, block(10), &white, &half);
    f.layout(px(40, 40));
    Array<uint8_t> pixels = render(f.tree, 40, 40);
    // The root's background covers the canvas past the root's box.
    CHECK(pixel(pixels, 40, 30, 35) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 10, 2) == "0 255 0 255");
    CHECK(pixel(pixels, 40, 10, 10) == "0 0 255 255");
    CHECK(pixel(pixels, 40, 10, 28) == "255 128 128 255");
}

TEST_CASE("a replaced box takes its natural size and ratio where its style leaves a size auto") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode both = replaced(f, root, block(), natural(100, 50));
    PrLayoutBoxStyle wide = block();
    wide.width = prLayoutLengthPx(200);
    PrLayoutNode scaled = replaced(f, root, wide, natural(100, 50));
    PrLayoutNode ratio = replaced(f, root, block(), natural(-1, -1, 2));
    PrLayoutNode none = replaced(f, root, block(), natural(-1, -1));
    PrLayoutBoxStyle limited = block();
    limited.maxWidth = prLayoutLengthPx(50);
    PrLayoutNode kept = replaced(f, root, limited, natural(100, 50));
    PrLayoutBoxStyle centered = block();
    centered.margin[PrRectSide_Left] = prLayoutLengthAuto();
    centered.margin[PrRectSide_Right] = prLayoutLengthAuto();
    PrLayoutNode middle = replaced(f, root, centered, natural(100, 10));
    f.layout(px(400, 300));
    checkRect(f.bounds(both), 0, 0, 100, 50);
    checkRect(f.bounds(scaled), 0, 50, 200, 150);
    // A ratio alone fills the containing block's width.
    checkRect(f.bounds(ratio), 0, 150, 400, 350);
    // With no natural dimensions, the size is the default object size.
    checkRect(f.bounds(none), 0, 350, 300, 500);
    // A limit keeps the ratio.
    checkRect(f.bounds(kept), 0, 500, 50, 525);
    checkRect(f.bounds(middle), 150, 525, 250, 535);
    CHECK(verified(f.tree));

    // New natural dimensions lay it out again.
    prLayoutNodeSetNaturalSize(f.tree, both, natural(10, 10));
    f.layout(px(400, 300));
    checkRect(f.bounds(both), 0, 0, 10, 10);
    CHECK(verified(f.tree));
}

TEST_CASE("a replaced box's ratio transfers its used size, its limits applied, to its auto size") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    // height: 20px; min-height: 30px: 30 tall, so 60 wide.
    PrLayoutBoxStyle raised = block();
    raised.height = prLayoutLengthPx(20);
    raised.minHeight = prLayoutLengthPx(30);
    PrLayoutNode tall = replaced(f, root, raised, natural(80, 40));
    // width: 100px; max-width: 50px: 50 wide, so 25 tall.
    PrLayoutBoxStyle capped = block();
    capped.width = prLayoutLengthPx(100);
    capped.maxWidth = prLayoutLengthPx(50);
    PrLayoutNode narrow = replaced(f, root, capped, natural(80, 40));
    f.layout(px(400, 300));
    checkRect(f.bounds(tall), 0, 0, 60, 30);
    checkRect(f.bounds(narrow), 0, 30, 50, 55);
    CHECK(verified(f.tree));
}

TEST_CASE("a block's aspect ratio gives an auto size from the other, its limits applied first") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle wide = block();
    wide.aspectRatio = 2;
    // Both sizes auto: the width fills the containing block, and the height follows it.
    PrLayoutNode filled = f.element(root, wide);
    // A height of 100px gives the width, which no longer fills.
    PrLayoutBoxStyle tall = wide;
    tall.height = prLayoutLengthPx(100);
    PrLayoutNode given = f.element(root, tall);
    // A max-height of 50px clamps the height before it transfers.
    PrLayoutBoxStyle capped = tall;
    capped.maxHeight = prLayoutLengthPx(50);
    PrLayoutNode clamped = f.element(root, capped);
    // A max-width of 100px clamps the width, which the height follows.
    PrLayoutBoxStyle narrow = block();
    narrow.aspectRatio = 1;
    narrow.maxWidth = prLayoutLengthPx(100);
    PrLayoutNode limited = f.element(root, narrow);
    // Auto margins share the space that a width from the ratio leaves, as they do for a given width.
    PrLayoutBoxStyle centered = tall;
    centered.margin[PrRectSide_Left] = prLayoutLengthAuto();
    centered.margin[PrRectSide_Right] = prLayoutLengthAuto();
    PrLayoutNode middle = f.element(root, centered);
    f.layout(px(600, 400));
    checkRect(f.bounds(filled), 0, 0, 600, 300);
    checkRect(f.bounds(given), 0, 300, 200, 400);
    checkRect(f.bounds(clamped), 0, 400, 100, 450);
    checkRect(f.bounds(limited), 0, 450, 100, 550);
    checkRect(f.bounds(middle), 200, 550, 400, 650);
    CHECK(verified(f.tree));
}

TEST_CASE("a block's block size from its aspect ratio grows to its content, unless it scrolls or has a minimum") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle square = block();
    square.width = prLayoutLengthPx(100);
    square.aspectRatio = 1;
    PrLayoutNode grows = f.element(root, square);
    f.element(grows, block(300));
    PrLayoutBoxStyle hidden = square;
    hidden.overflowX = PrLayoutOverflow_Hidden;
    hidden.overflowY = PrLayoutOverflow_Hidden;
    PrLayoutNode scrolls = f.element(root, hidden);
    f.element(scrolls, block(300));
    PrLayoutBoxStyle least = square;
    least.minHeight = prLayoutLengthPx(0);
    PrLayoutNode minimum = f.element(root, least);
    f.element(minimum, block(300));
    f.layout(px(600, 400));
    CHECK(f.bounds(grows).bottom - f.bounds(grows).top == 300.0f);
    CHECK(f.bounds(scrolls).bottom - f.bounds(scrolls).top == 100.0f);
    CHECK(f.bounds(minimum).bottom - f.bounds(minimum).top == 100.0f);
    CHECK(verified(f.tree));
}

TEST_CASE("a block's block size from its aspect ratio is definite, and is not auto for margin collapsing") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle strip = block();
    strip.width = prLayoutLengthPx(100);
    strip.aspectRatio = 4;
    PrLayoutNode box = f.element(root, strip);
    // A child's percentage height resolves against the 25px the ratio gives.
    PrLayoutBoxStyle half = block();
    half.height = prLayoutLengthPercent(40);
    PrLayoutNode child = f.element(box, half);
    // The last child's margin neither escapes the box nor grows it: its content ends at the child.
    PrLayoutBoxStyle spaced = block(5);
    spaced.margin[PrRectSide_Bottom] = prLayoutLengthPx(20);
    f.element(box, spaced);
    PrLayoutNode next = f.element(root, block(10));
    f.layout(px(600, 400));
    checkRect(f.bounds(box), 0, 0, 100, 25);
    checkRect(f.bounds(child), 0, 0, 100, 10);
    CHECK(f.bounds(next).top == 25.0f);
    CHECK(verified(f.tree));
}

TEST_CASE("an aspect ratio relates the boxes box-sizing names, or content boxes where auto is given with it") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle border = block();
    border.width = prLayoutLengthPx(100);
    border.padding[PrRectSide_Top] = prLayoutLengthPx(10);
    border.padding[PrRectSide_Bottom] = prLayoutLengthPx(10);
    border.boxSizing = PrLayoutBoxSizing_BorderBox;
    border.aspectRatio = 1;
    PrLayoutNode borderBoxes = f.element(root, border);
    PrLayoutBoxStyle withAuto = border;
    withAuto.aspectRatioAuto = 1;
    PrLayoutNode contentBoxes = f.element(root, withAuto);
    PrLayoutBoxStyle content = border;
    content.boxSizing = PrLayoutBoxSizing_ContentBox;
    PrLayoutNode contentSizing = f.element(root, content);
    f.layout(px(600, 400));
    CHECK(f.bounds(borderBoxes).bottom - f.bounds(borderBoxes).top == 100.0f);
    CHECK(f.bounds(contentBoxes).bottom - f.bounds(contentBoxes).top == 120.0f);
    CHECK(f.bounds(contentSizing).bottom - f.bounds(contentSizing).top == 120.0f);
    CHECK(verified(f.tree));
}

TEST_CASE("a replaced box's aspect ratio replaces its natural one, unless auto is given with the ratio") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle square = block();
    square.aspectRatio = 1;
    // The natural width stays, and the ratio gives the height.
    PrLayoutNode own = replaced(f, root, square, natural(100, 50));
    PrLayoutBoxStyle yields = square;
    yields.aspectRatioAuto = 1;
    PrLayoutNode yielded = replaced(f, root, yields, natural(100, 50));
    // With no natural ratio, auto given with the ratio takes the ratio: the width fills, and the height follows.
    PrLayoutNode none = replaced(f, root, yields, natural(-1, -1));
    f.layout(px(400, 300));
    checkRect(f.bounds(own), 0, 0, 100, 100);
    checkRect(f.bounds(yielded), 0, 100, 100, 150);
    checkRect(f.bounds(none), 0, 150, 400, 550);
    CHECK(verified(f.tree));
}

TEST_CASE("a box out of flow sizes the axis its aspect ratio depends on through the ratio, not by stretching") {
    Fixture f;
    PrLayoutBoxStyle holder = block(100);
    holder.width = prLayoutLengthPx(200);
    holder.position = PrLayoutPosition_Relative;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, holder);
    PrLayoutBoxStyle placed = block();
    placed.position = PrLayoutPosition_Absolute;
    placed.aspectRatio = 1;
    // Insets in the block axis alone: the width depends on the stretched height.
    PrLayoutBoxStyle columnar = placed;
    columnar.inset[PrRectSide_Top] = prLayoutLengthPx(0);
    columnar.inset[PrRectSide_Bottom] = prLayoutLengthPx(0);
    columnar.inset[PrRectSide_Left] = prLayoutLengthPx(0);
    PrLayoutNode fromHeight = f.element(root, columnar);
    // Insets in both axes: the block axis depends on the stretched width.
    PrLayoutBoxStyle all = placed;
    for (uint32_t side = 0; side < PrRectSide_Count; ++side)
        all.inset[side] = prLayoutLengthPx(0);
    PrLayoutNode fromWidth = f.element(root, all);
    // Its content grows it past the ratio, as the automatic minimum of a box in flow does.
    PrLayoutBoxStyle wide = placed;
    wide.width = prLayoutLengthPx(100);
    wide.aspectRatio = 2;
    PrLayoutNode grown = f.element(root, wide);
    f.element(grown, block(100));
    f.layout(px(400, 300));
    checkRect(f.bounds(fromHeight), 0, 0, 100, 100);
    checkRect(f.bounds(fromWidth), 0, 0, 200, 200);
    checkRect(f.bounds(grown), 0, 0, 100, 100);
    CHECK(verified(f.tree));
}

TEST_CASE("a box's aspect ratio and definite block size give its intrinsic sizes, floored by its content's minimum") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle floating = block();
    floating.floating = PrLayoutFloat_Left;
    PrLayoutNode wide = f.element(root, floating);
    PrLayoutBoxStyle ratio = block(50);
    ratio.aspectRatio = 2;
    f.element(wide, ratio);
    PrLayoutNode narrow = f.element(root, floating);
    PrLayoutBoxStyle small = block(20);
    small.aspectRatio = 1;
    PrLayoutNode inner = f.element(narrow, small);
    PrLayoutBoxStyle word = block(10);
    word.width = prLayoutLengthPx(60);
    f.element(inner, word);
    f.layout(px(600, 400));
    CHECK(f.bounds(wide).right - f.bounds(wide).left == 100.0f);
    CHECK(f.bounds(narrow).right - f.bounds(narrow).left == 60.0f);
    CHECK(verified(f.tree));
}

TEST_CASE("an inline replaced box sits on the baseline at its bottom margin edge, and lines break around it") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    f.text(root, "a");
    PrLayoutNode image = replaced(f, root, inlineBox(), natural(20, 40));
    PrLayoutNode after = f.text(root, "b");
    f.layout(px(400, 300));
    PrRect box = f.bounds(image);
    PrRect text = f.bounds(after);
    CHECK(box.right - box.left == 20.0f);
    CHECK(box.top == 0.0f);
    // The text's baseline is the box's bottom.
    CHECK(text.top < box.bottom);
    CHECK(text.bottom > box.bottom);
    CHECK(text.left >= box.right);

    // Too narrow for the text and the box together, the box goes to a line of its own.
    f.layout(px(25, 300));
    PrRect wrapped = f.bounds(image);
    CHECK(wrapped.left == 0.0f);
    CHECK(wrapped.top > 0.0f);
    CHECK(verified(f.tree));
    CHECK(f.hit(PrVec2{5, wrapped.top + 5}) == image);
}

TEST_CASE("a replaced box's content fits its content box as object-fit says, and changing it lays out nothing") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle box = block();
    box.width = prLayoutLengthPx(40);
    box.height = prLayoutLengthPx(20);
    PrLayoutDecorationStyle contain = prLayoutDecorationStyleDefault();
    contain.objectFit = PrLayoutObjectFit_Contain;
    PrLayoutNode filled = replaced(f, root, box, natural(10, 10));
    PrLayoutNode fitted = replaced(f, root, box, natural(10, 10), &contain);
    PrLayoutContent red = solid(PrColor{1, 0, 0, 1}, 10, 10);
    prLayoutNodeSetContent(f.tree, filled, &red);
    prLayoutNodeSetContent(f.tree, fitted, &red);
    prDrawPictureRelease(red.picture);
    f.layout(px(40, 40));
    Array<uint8_t> pixels = render(f.tree, 40, 40);
    // Fill stretches the content over the box; contain keeps its ratio, centered.
    CHECK(pixel(pixels, 40, 2, 10) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 38, 10) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 5, 30) == "0 0 0 0");
    CHECK(pixel(pixels, 40, 20, 30) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 35, 30) == "0 0 0 0");

    // New content records again and lays out nothing.
    PrLayoutContent blue = solid(PrColor{0, 0, 1, 1}, 10, 10);
    prLayoutNodeSetContent(f.tree, filled, &blue);
    prDrawPictureRelease(blue.picture);
    CHECK(prLayoutNodeContent(f.tree, filled).picture == blue.picture);
    f.layout(px(40, 40));
    CHECK(prLayoutTreeStats(f.tree).blocksLaidOut == 0);
    pixels = render(f.tree, 40, 40);
    CHECK(pixel(pixels, 40, 2, 10) == "0 0 255 255");
    CHECK(verified(f.tree));
}

TEST_CASE("an image's content covers its natural size, which object-fit and object-position place") {
    Fixture f;
    // An image of a red texel beside a blue one, in a natural size twice as wide as it is tall.
    const uint8_t texels[8] = {255, 0, 0, 255, 0, 0, 255, 255};
    const PrTextureSource* image =
        prTextureSourceCreateCopy(PrPixelView{texels, 8, {2, 1}}, PrPixelFormat_Rgba8, PrTextureAlpha_Straight);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle box = block();
    box.width = prLayoutLengthPx(40);
    box.height = prLayoutLengthPx(40);
    PrLayoutDecorationStyle start = prLayoutDecorationStyleDefault();
    start.objectFit = PrLayoutObjectFit_Cover;
    start.objectPositionX = prLayoutLengthPercent(0);
    PrLayoutDecorationStyle end = start;
    end.objectPositionX = prLayoutLengthPercent(100);
    PrLayoutNode left = replaced(f, root, box, natural(20, 10), &start);
    PrLayoutNode right = replaced(f, root, box, natural(20, 10), &end);
    PrLayoutContent content{};
    content.kind = PrLayoutContentKind_Image;
    content.image = image;
    prLayoutNodeSetContent(f.tree, left, &content);
    prLayoutNodeSetContent(f.tree, right, &content);
    prTextureSourceRelease(image);
    CHECK(prLayoutNodeContent(f.tree, left).image == image);
    f.layout(px(40, 80));
    Array<uint8_t> pixels = render(f.tree, 40, 80);
    // Cover scales the image to 80 by 40, which shows its red half at the start and its blue half at the end.
    CHECK(pixel(pixels, 40, 10, 20) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 30, 60) == "0 0 255 255");
    CHECK(verified(f.tree));
}

TEST_CASE("an image drawn smaller than its texels is minified from its mip levels, unless it is pixelated") {
    Fixture f;
    // A checkerboard of black and white texels, 9 by 9, whose middle texel is white.
    uint8_t texels[9 * 9 * 4];
    for (uint32_t i = 0; i < 9 * 9; ++i) {
        uint8_t value = (i % 9 + i / 9) % 2 == 0 ? 255 : 0;
        texels[i * 4] = texels[i * 4 + 1] = texels[i * 4 + 2] = value;
        texels[i * 4 + 3] = 255;
    }
    const PrTextureSource* image =
        prTextureSourceCreateCopy(PrPixelView{texels, 9 * 4, {9, 9}}, PrPixelFormat_Rgba8, PrTextureAlpha_None);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle box = block();
    box.width = prLayoutLengthPx(1);
    box.height = prLayoutLengthPx(1);
    PrLayoutNode smooth = replaced(f, root, box, natural(9, 9));
    PrLayoutNode crisp = replaced(f, root, box, natural(9, 9));
    PrLayoutContent content{};
    content.kind = PrLayoutContentKind_Image;
    content.image = image;
    prLayoutNodeSetContent(f.tree, smooth, &content);
    content.rendering = PrLayoutImageRendering_Pixelated;
    prLayoutNodeSetContent(f.tree, crisp, &content);
    prTextureSourceRelease(image);
    f.layout(px(4, 4));
    Array<uint8_t> pixels = render(f.tree, 4, 4);
    // The one pixel of the box covers every texel. The mip levels average the texels to a gray, whereas the nearest
    // texel is white.
    uint8_t averaged = pixels[0];
    CHECK(averaged > 40);
    CHECK(averaged < 215);
    CHECK(pixel(pixels, 4, 0, 1) == "255 255 255 255");
    CHECK(verified(f.tree));
}

TEST_CASE("a background image drawn smaller than its texels is minified as a replaced image of that size is") {
    Fixture f;
    // A checkerboard of black and white texels, 9 by 9, whose middle texel is white.
    uint8_t texels[9 * 9 * 4];
    for (uint32_t i = 0; i < 9 * 9; ++i) {
        uint8_t value = (i % 9 + i / 9) % 2 == 0 ? 255 : 0;
        texels[i * 4] = texels[i * 4 + 1] = texels[i * 4 + 2] = value;
        texels[i * 4 + 3] = 255;
    }
    const PrTextureSource* image =
        prTextureSourceCreateCopy(PrPixelView{texels, 9 * 4, {9, 9}}, PrPixelFormat_Rgba8, PrTextureAlpha_None);
    // Row 0: a replaced image and a background, each 1px. Row 1: a pixelated background of 1px.
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle box = block();
    box.width = prLayoutLengthPx(1);
    box.height = prLayoutLengthPx(1);
    PrLayoutNode shown = replaced(f, root, box, natural(9, 9));
    PrLayoutContent content{};
    content.kind = PrLayoutContentKind_Image;
    content.image = image;
    prLayoutNodeSetContent(f.tree, shown, &content);
    PrLayoutBackgroundLayer layer = prLayoutBackgroundLayerDefault();
    layer.kind = PrLayoutImageKind_Image;
    layer.image = image;
    layer.natural = natural(9, 9);
    layer.sizeX = prLayoutLengthPx(1);
    layer.sizeY = prLayoutLengthPx(1);
    backgroundBox(f, root, 1, 1, &layer, 1);
    layer.rendering = PrLayoutImageRendering_Pixelated;
    backgroundBox(f, root, 1, 1, &layer, 1);
    prTextureSourceRelease(image);
    f.layout(px(4, 4));
    Array<uint8_t> pixels = render(f.tree, 4, 4);
    // The mip levels average the texels to a gray, the same for the image and the background, whereas the nearest texel
    // is white.
    uint8_t averaged = pixels[0];
    CHECK(averaged > 40);
    CHECK(averaged < 215);
    CHECK(pixel(pixels, 4, 0, 1) == pixel(pixels, 4, 0, 0));
    CHECK(pixel(pixels, 4, 0, 2) == "255 255 255 255");
    CHECK(verified(f.tree));
}

TEST_CASE("an image is drawn from the preview that has enough texels for the size of its box") {
    Fixture f;
    // A white picture of 64 texels a side, with a red preview of 8, so that a pixel tells which one was drawn.
    uint8_t red[8 * 8 * 4];
    for (uint32_t i = 0; i < 8 * 8; ++i) {
        red[i * 4] = red[i * 4 + 3] = 255;
        red[i * 4 + 1] = red[i * 4 + 2] = 0;
    }
    const PrTextureSource* preview =
        prTextureSourceCreateCopy(PrPixelView{red, 8 * 4, {8, 8}}, PrPixelFormat_Rgba8, PrTextureAlpha_None);
    PrTextureSourceDesc whole{
        .texture = prTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{64, 64}, PrTextureAlpha_None),
        .read = [](void* PR_NULLABLE, PrTextureRead* read) {
            prMemFill(prTextureReadStorage(read), 255, 64 * 64 * 4);
            prTextureReadComplete(read, PrStatus_Ok);
        },
        .previews = &preview,
        .previewCount = 1,
    };
    const PrTextureSource* image = prTextureSourceCreate(&whole);
    prTextureSourceRelease(preview);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle small = block();
    small.width = prLayoutLengthPx(8);
    small.height = prLayoutLengthPx(8);
    PrLayoutBoxStyle large = block();
    large.width = prLayoutLengthPx(32);
    large.height = prLayoutLengthPx(32);
    PrLayoutNode thumbnail = replaced(f, root, small, natural(64, 64));
    PrLayoutNode view = replaced(f, root, large, natural(64, 64));
    PrLayoutContent content{};
    content.kind = PrLayoutContentKind_Image;
    content.image = image;
    prLayoutNodeSetContent(f.tree, thumbnail, &content);
    content.priority = PrTextureCachePriority_High;
    prLayoutNodeSetContent(f.tree, view, &content);
    CHECK(prLayoutNodeContent(f.tree, view).priority == PrTextureCachePriority_High);
    prTextureSourceRelease(image);
    f.layout(px(40, 40));
    Array<uint8_t> pixels = render(f.tree, 40, 40);
    // The box of 8 px shows the preview, over its whole extent, and the box of 32 px shows the picture.
    CHECK(pixel(pixels, 40, 0, 0) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 7, 7) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 0, 8) == "255 255 255 255");
    CHECK(pixel(pixels, 40, 31, 39) == "255 255 255 255");
    CHECK(verified(f.tree));
}

TEST_CASE("a background that text clips is painted again when a layer in its flow paints its text otherwise") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutDecorationStyle clipped = prLayoutDecorationStyleDefault();
    clipped.background = prColor16FromColor(PrColor{0, 0, 1, 1});
    clipped.backgroundClip = PrLayoutBackgroundClip_Text;
    PrLayoutNode box = f.element(root, block(), &clipped);
    PrLayoutEffectStyle layered = prLayoutEffectStyleDefault();
    layered.layer = true;
    PrLayoutNode inner = f.element(box, block(), nullptr, &layered);
    f.text(inner, "ab");
    f.layout(px(100, 100));
    renderPaint(f.tree, 100, 100);
    CHECK(verified(f.tree));

    // An underline, which changes the layer's painting and not its layout, is text that the box's background reads.
    PrLayoutDecorationStyle underlined = prLayoutDecorationStyleDefault();
    underlined.textDecorationLine = PrLayoutTextDecorationLine_Underline;
    prLayoutNodeSetStyle(f.tree, inner, f.style(block(), &underlined, &layered));
    f.layout(px(100, 100));
    renderPaint(f.tree, 100, 100);
    CHECK(verified(f.tree));
}

TEST_CASE("a scroll container's background that text clips stays with the box, and its text's coverage scrolls") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle scroller = block(40);
    scroller.overflowX = PrLayoutOverflow_Hidden;
    scroller.overflowY = PrLayoutOverflow_Hidden;
    PrLayoutBackgroundLayer band = textBand(kRedStops, 20);
    PrLayoutNode box = prLayoutNodeCreateElement(f.tree, root, textClipped(f, scroller, &band, 1));
    Array<PrLayoutNode> lines = addLines(f, box, 8);
    f.layout(px(100, 100));
    renderPaint(f.tree, 100, 100);

    // Scrolled after a paint, so that the recording made before the scroll plays: the band stays at the box's top, over
    // the text that scrolled there.
    PrLayoutScrollVec offsets[] = {scrollPx(0, 20), scrollPx(0, 7)};
    for (PrLayoutScrollVec offset : offsets) {
        prLayoutNodeSetScroll(f.tree, box, offset);
        Array<uint8_t> clipped = render(f.tree, 100, 40);
        CHECK(verified(f.tree));
        prLayoutNodeSetStyle(f.tree, box, f.style(scroller));
        colorLines(f, lines, PR_COLOR16(0, 0, 0, 1));
        f.layout(px(100, 100));
        Array<uint8_t> plain = render(f.tree, 100, 40);
        checkTextClipped(clipped, plain, 100, 40, 20);
        prLayoutNodeSetStyle(f.tree, box, textClipped(f, scroller, &band, 1));
        colorLines(f, lines, PR_COLOR16(0, 0, 0, 0));
        f.layout(px(100, 100));
    }
}

TEST_CASE("a scroll inside a box whose background text clips moves the text that the background shows through") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBackgroundLayer band = textBand(kRedStops, 20);
    PrLayoutNode box = prLayoutNodeCreateElement(f.tree, root, textClipped(f, block(), &band, 1));
    PrLayoutBoxStyle scroller = block(40);
    scroller.overflowX = PrLayoutOverflow_Hidden;
    scroller.overflowY = PrLayoutOverflow_Hidden;
    PrLayoutNode inner = f.element(box, scroller);
    Array<PrLayoutNode> lines = addLines(f, inner, 8);
    f.layout(px(100, 100));
    renderPaint(f.tree, 100, 100);

    prLayoutNodeSetScroll(f.tree, inner, scrollPx(0, 13));
    Array<uint8_t> clipped = render(f.tree, 100, 40);
    CHECK(verified(f.tree));
    prLayoutNodeSetStyle(f.tree, box, f.style(block()));
    colorLines(f, lines, PR_COLOR16(0, 0, 0, 1));
    f.layout(px(100, 100));
    Array<uint8_t> plain = render(f.tree, 100, 40);
    checkTextClipped(clipped, plain, 100, 40, 20);
}

TEST_CASE("a scroll container's background that its content holds is recorded once, though each phase enters it") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle scroller = block(40);
    scroller.overflowX = PrLayoutOverflow_Hidden;
    scroller.overflowY = PrLayoutOverflow_Hidden;
    PrLayoutDecorationStyle local = background(PrColor{0, 0, 1, 0.5f});
    local.backgroundAttachment = PrLayoutBackgroundAttachment_Local;
    PrLayoutNode box = f.element(root, scroller, &local);
    f.text(f.element(box, block()), "line");
    f.layout(px(100, 100));
    CHECK(pixel(render(f.tree, 100, 40), 100, 90, 30) == "0 0 128 128");
}

TEST_CASE("the text of a relatively positioned box in the flow masks a background that text clips where it is moved") {
    // The line, at the box's top in flow, is moved down 20px, out of the red band and into the blue beneath.
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBackgroundLayer band = textBand(kRedStops, 20);
    PrLayoutNode box = prLayoutNodeCreateElement(f.tree, root, textClipped(f, block(40), &band, 1));
    Array<PrLayoutNode> lines = addLines(f, box, 1);
    PrLayoutBoxStyle moved = block();
    moved.position = PrLayoutPosition_Relative;
    moved.inset[PrRectSide_Top] = prLayoutLengthPx(20);
    PrLayoutStyle record = prLayoutStyleDefault();
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &moved);
    PrLayoutColorStyle transparent = prLayoutColorStyleDefault();
    transparent.color = PR_COLOR16(0, 0, 0, 0);
    record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(f.tree, &transparent);
    prLayoutNodeSetStyle(f.tree, lines[0], prLayoutStyleIntern(f.tree, &record));
    f.layout(px(100, 100));
    Array<uint8_t> clipped = render(f.tree, 100, 40);
    prLayoutNodeSetStyle(f.tree, box, f.style(block(40)));
    transparent.color = PR_COLOR16(0, 0, 0, 1);
    record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(f.tree, &transparent);
    prLayoutNodeSetStyle(f.tree, lines[0], prLayoutStyleIntern(f.tree, &record));
    f.layout(px(100, 100));
    Array<uint8_t> plain = render(f.tree, 100, 40);
    checkTextClipped(clipped, plain, 100, 40, 0);
}

TEST_CASE("the parts of a background that text clips blend among themselves, as one group masked by the text") {
    // White multiplies the blue color beneath it to blue within the text; it would show white if it blended with the
    // transparent start of a group of its own.
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBackgroundLayer white = textBand(kWhiteStops, 40);
    white.blendMode = PrDrawBlendMode_Multiply;
    PrLayoutNode box = prLayoutNodeCreateElement(f.tree, root, textClipped(f, block(40), &white, 1));
    Array<PrLayoutNode> lines = addLines(f, box, 1);
    f.layout(px(100, 100));
    Array<uint8_t> clipped = render(f.tree, 100, 40);
    prLayoutNodeSetStyle(f.tree, box, f.style(block(40)));
    colorLines(f, lines, PR_COLOR16(0, 0, 0, 1));
    f.layout(px(100, 100));
    Array<uint8_t> plain = render(f.tree, 100, 40);
    checkTextClipped(clipped, plain, 100, 40, 0);
}

TEST_CASE("a background that text clips to one gradient fills the text with the gradient, and masks no group") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = prLayoutNodeCreateElement(f.tree, root, textFilled(f, block(40), textBand(kSplitStops, 40)));
    Array<PrLayoutNode> lines = addLines(f, box, 2);
    f.layout(px(100, 100));
    CHECK_FALSE(masksGroup(f.tree));
    Array<uint8_t> clipped = render(f.tree, 100, 40);
    prLayoutNodeSetStyle(f.tree, box, f.style(block(40)));
    colorLines(f, lines, PR_COLOR16(0, 0, 0, 1));
    f.layout(px(100, 100));
    Array<uint8_t> plain = render(f.tree, 100, 40);
    checkTextClipped(clipped, plain, 100, 40, 20);
}

TEST_CASE("text that a transform moves takes the gradient that text clips from where it is moved to") {
    // The line, at the box's top in flow, is moved down 20px, out of the red half and into the blue.
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = prLayoutNodeCreateElement(f.tree, root, textFilled(f, block(40), textBand(kSplitStops, 40)));
    PrLayoutEffectStyle moved = prLayoutEffectStyleDefault();
    moved.transform = prLayoutTransformFromAffine2(prAffine2Translate(PrVec2{0, 20}));
    PrLayoutNode inner = f.element(box, block(), nullptr, &moved);
    Array<PrLayoutNode> lines = addLines(f, inner, 1);
    f.layout(px(100, 100));
    CHECK_FALSE(masksGroup(f.tree));
    Array<uint8_t> clipped = render(f.tree, 100, 40);
    prLayoutNodeSetStyle(f.tree, box, f.style(block(40)));
    colorLines(f, lines, PR_COLOR16(0, 0, 0, 1));
    f.layout(px(100, 100));
    Array<uint8_t> plain = render(f.tree, 100, 40);
    checkTextClipped(clipped, plain, 100, 40, 0);
}

TEST_CASE("text with color glyphs masks a background that text clips, since its glyphs paint their own colors") {
    Fixture f;
    f.family("Twemoji.ttf", "twemoji-glyf_colr_1");
    const PrFontFallbackFamily families[] = {{"twemoji-glyf_colr_1", 0, PrFontGeneric_None}};
    prFontSetSetFallbackFamilies(f.fonts, families, 1);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = prLayoutNodeCreateElement(f.tree, root, textFilled(f, block(40), textBand(kSplitStops, 40)));
    f.text(box, "a\xf0\x9f\x98\x80");
    f.layout(px(100, 100));
    CHECK(masksGroup(f.tree));
    CHECK(verified(f.tree));
}

TEST_CASE("a paint draws the texture of an image that is pending, which draws the image once it arrives") {
    Fixture f;
    PrTextureCache* cache = harnessTextureCacheCreate(harnessMemoryDevice());
    prLayoutTreeSetTextures(f.tree, cache);
    LaterImage later;
    const PrTextureSource* image = later.source({4, 4});
    // A replaced box of the image, above a box with the image as its background.
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle box = block();
    box.width = prLayoutLengthPx(4);
    box.height = prLayoutLengthPx(4);
    PrLayoutNode shown = replaced(f, root, box, natural(4, 4));
    PrLayoutContent content{};
    content.kind = PrLayoutContentKind_Image;
    content.image = image;
    prLayoutNodeSetContent(f.tree, shown, &content);
    PrLayoutBackgroundLayer layer = prLayoutBackgroundLayerDefault();
    layer.kind = PrLayoutImageKind_Image;
    layer.image = image;
    layer.natural = natural(4, 4);
    backgroundBox(f, root, 4, 4, &layer, 1);
    prTextureSourceRelease(image);
    f.layout(px(8, 8));

    Array<uint8_t> pixels = renderPaint(f.tree, 8, 8);
    CHECK(prLayoutTreePaintsPending(f.tree));
    CHECK(prLayoutTreeStats(f.tree).layersRecorded != 0);
    CHECK(pixel(pixels, 8, 1, 1) == "0 0 0 0");
    CHECK(pixel(pixels, 8, 1, 5) == "0 0 0 0");
    uint32_t reads = later.waiting.count();
    CHECK(reads != 0);

    // A paint before the texture arrives keeps the recordings, and starts no other read.
    pixels = renderPaint(f.tree, 8, 8);
    CHECK(prLayoutTreePaintsPending(f.tree));
    CHECK(prLayoutTreeStats(f.tree).layersRecorded == 0);
    CHECK(pixel(pixels, 8, 1, 1) == "0 0 0 0");
    CHECK(later.waiting.count() == reads);
    CHECK(verified(f.tree));

    // The texture holds what arrives, which the recordings draw without being recorded again.
    later.arrive();
    CHECK(verified(f.tree));
    pixels = renderPaint(f.tree, 8, 8);
    CHECK(!prLayoutTreePaintsPending(f.tree));
    CHECK(prLayoutTreeStats(f.tree).layersRecorded == 0);
    CHECK(pixel(pixels, 8, 1, 1) == "255 0 0 255");
    CHECK(pixel(pixels, 8, 1, 5) == "255 0 0 255");
    CHECK(pixel(pixels, 8, 5, 1) == "0 0 0 0");
    CHECK(verified(f.tree));

    // A paint with nothing pending is not recorded again.
    pixels = renderPaint(f.tree, 8, 8);
    CHECK(prLayoutTreeStats(f.tree).layersRecorded == 0);
    CHECK(pixel(pixels, 8, 1, 1) == "255 0 0 255");
    prLayoutTreeSetTextures(f.tree, nullptr);
    prTextureCacheDestroy(cache);
}

TEST_CASE("a painter whose drawing awaits a texture draws it once it arrives, without being painted again") {
    Fixture f;
    PrTextureCache* cache = harnessTextureCacheCreate(harnessMemoryDevice());
    prLayoutTreeSetTextures(f.tree, cache);
    LaterImage later;
    const PrTextureSource* image = later.source({4, 4});
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle box = block();
    box.width = prLayoutLengthPx(4);
    box.height = prLayoutLengthPx(4);
    PrLayoutNode node = replaced(f, root, box, prLayoutNaturalSizeNone());
    // The painter draws the image from the cache, as an SVG's raster is drawn, and counts its calls.
    struct Painter {
        PrTextureCache* cache;
        const PrTextureSource* image;
        uint32_t calls = 0;
    } painter{cache, image};
    PrLayoutContent content{};
    content.kind = PrLayoutContentKind_Painter;
    content.painter.paint = [](void* PR_NULLABLE context, PrVec2 extent, PrDrawRecorder* recorder) {
        Painter& p = *static_cast<Painter*>(context);
        ++p.calls;
        const PrTexture* texture = nullptr;
        PrTextureCacheState state = prDrawRealize(recorder, p.cache, p.image, prTextureCacheAskEncoded(0), &texture);
        // The cache holds the texture until the picture does.
        prTextureRelease(texture);
        if (state == PrTextureCacheState_Failed)
            return;
        PrRect rect{0, 0, extent.x, extent.y};
        PrDrawBrush brush = prDrawBrushImage(prDrawSourceTexture(texture, PrRect{0, 0, 4, 4}, 0), rect,
            PrDrawSampling_Nearest);
        prDrawShape(recorder, prDrawGeometryRect(rect), {.brush = &brush});
    };
    content.painter.context = &painter;
    prLayoutNodeSetContent(f.tree, node, &content);
    f.layout(px(8, 8));

    Array<uint8_t> pixels = renderPaint(f.tree, 8, 8);
    CHECK(painter.calls == 1);
    CHECK(prLayoutTreePaintsPending(f.tree));
    CHECK(pixel(pixels, 8, 1, 1) == "0 0 0 0");
    // A paint before the texture arrives keeps the recording, so the painter is not called.
    pixels = renderPaint(f.tree, 8, 8);
    CHECK(painter.calls == 1);
    CHECK(prLayoutTreePaintsPending(f.tree));

    // The texture draws what arrives, so the recording stays.
    later.arrive();
    CHECK(!prLayoutTreeTexturesStale(f.tree));
    pixels = renderPaint(f.tree, 8, 8);
    CHECK(painter.calls == 1);
    CHECK(!prLayoutTreePaintsPending(f.tree));
    CHECK(pixel(pixels, 8, 1, 1) == "255 0 0 255");
    prLayoutTreeSetTextures(f.tree, nullptr);
    prTextureSourceRelease(image);
    prTextureCacheDestroy(cache);
}

TEST_CASE("a tree without a texture cache draws no image, and its paint is not pending") {
    Fixture f;
    const uint8_t texels[4] = {255, 0, 0, 255};
    const PrTextureSource* image =
        prTextureSourceCreateCopy(PrPixelView{texels, 4, {1, 1}}, PrPixelFormat_Rgba8, PrTextureAlpha_None);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle box = block();
    box.width = prLayoutLengthPx(4);
    box.height = prLayoutLengthPx(4);
    PrLayoutNode shown = replaced(f, root, box, natural(4, 4));
    PrLayoutContent content{};
    content.kind = PrLayoutContentKind_Image;
    content.image = image;
    prLayoutNodeSetContent(f.tree, shown, &content);
    PrLayoutBackgroundLayer layer = prLayoutBackgroundLayerDefault();
    layer.kind = PrLayoutImageKind_Image;
    layer.image = image;
    layer.natural = natural(4, 4);
    backgroundBox(f, root, 4, 4, &layer, 1);
    prTextureSourceRelease(image);
    f.layout(px(8, 8));
    Array<uint8_t> pixels = renderPaint(f.tree, 8, 8);
    CHECK(!prLayoutTreePaintsPending(f.tree));
    CHECK(pixel(pixels, 8, 1, 1) == "0 0 0 0");
    CHECK(pixel(pixels, 8, 1, 5) == "0 0 0 0");
    CHECK(verified(f.tree));
}

TEST_CASE("a paint holds the source of each image that it draws, and so keeps the image's texture in the cache") {
    Fixture f;
    // A cache with a budget of zero evicts, at each trim, every texture whose source only the cache holds.
    PrTextureCacheDesc desc = prTextureCacheDescDefault(harnessMemoryDevice());
    desc.budget = 0;
    PrTextureCache* cache = prTextureCacheCreate(&desc);
    prLayoutTreeSetTextures(f.tree, cache);
    const uint8_t red[4] = {255, 0, 0, 255};
    const uint8_t blue[4] = {0, 0, 255, 255};
    const PrTextureSource* content =
        prTextureSourceCreateCopy(PrPixelView{red, 4, {1, 1}}, PrPixelFormat_Rgba8, PrTextureAlpha_None);
    const PrTextureSource* backdrop =
        prTextureSourceCreateCopy(PrPixelView{blue, 4, {1, 1}}, PrPixelFormat_Rgba8, PrTextureAlpha_None);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle box = block();
    box.width = prLayoutLengthPx(4);
    box.height = prLayoutLengthPx(4);
    PrLayoutNode shown = replaced(f, root, box, natural(4, 4));
    PrLayoutContent image{};
    image.kind = PrLayoutContentKind_Image;
    image.image = content;
    prLayoutNodeSetContent(f.tree, shown, &image);
    PrLayoutBackgroundLayer layer = prLayoutBackgroundLayerDefault();
    layer.kind = PrLayoutImageKind_Image;
    layer.image = backdrop;
    layer.natural = natural(4, 4);
    PrLayoutNode backed = backgroundBox(f, root, 4, 4, &layer, 1);
    // The test keeps its reference to the background's image, to count the image's references.
    prTextureSourceRelease(content);
    f.layout(px(8, 8));
    const PrDrawPicture* kept = prLayoutTreePaint(f.tree);
    CHECK(prTextureCacheInfo(cache).textures == 2);

    // The tree lets go of the content's image and of the box with the background, and its next paints draw neither.
    PrLayoutContent none{};
    prLayoutNodeSetContent(f.tree, shown, &none);
    prLayoutTreeErase(f.tree, backed);
    f.layout(px(8, 8));
    for (uint32_t i = 0; i < 2; ++i) {
        Array<uint8_t> pixels = renderPaint(f.tree, 8, 8);
        CHECK(pixel(pixels, 8, 1, 1) == "0 0 0 0");
        CHECK(pixel(pixels, 8, 1, 5) == "0 0 0 0");
        prTextureCacheTrim(cache);
    }

    // The kept paint still holds the content's image, so the trims did not evict its texture, and it draws both images.
    CHECK(prTextureCacheInfo(cache).textures == 2);
    Array<uint8_t> pixels(8 * 8 * 4);
    PrPixels keptInto{pixels.data(), size_t(8) * 4, {8, 8}};
    REQUIRE(harnessRenderPicture(kept, keptInto) == PrStatus_Ok);
    CHECK(pixel(pixels, 8, 1, 1) == "255 0 0 255");
    CHECK(pixel(pixels, 8, 1, 5) == "0 0 255 255");

    // Freeing the kept paint lets go of both images' textures, which the cache forgets at its next trim. Only the cache
    // then holds the content's image.
    uint32_t held = prTextureSourceReferences(backdrop);
    prDrawPictureRelease(kept);
    prTextureCacheTrim(cache);
    prTextureCacheTrim(cache);
    CHECK(prTextureSourceReferences(backdrop) < held);
    CHECK(prTextureCacheInfo(cache).textures == 1);
    prTextureSourceRelease(backdrop);
    prLayoutTreeSetTextures(f.tree, nullptr);
    prTextureCacheDestroy(cache);
}

TEST_CASE("a background is painted within the box background-clip names, and an outline outside the border box") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    // A box 20 by 20 at 10,10, with 5px of padding, its background clipped to its content box, and an outline 2px wide
    // 1px outside its border box.
    PrLayoutBoxStyle box = block();
    box.width = prLayoutLengthPx(10);
    box.height = prLayoutLengthPx(10);
    for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
        box.margin[side] = prLayoutLengthPx(10);
        box.padding[side] = prLayoutLengthPx(5);
    }
    PrLayoutDecorationStyle decoration = background(PrColor{1, 0, 0, 1});
    decoration.backgroundClip = PrLayoutBackgroundClip_ContentBox;
    decoration.outlineStyle = PrDrawBorderStyle_Solid;
    decoration.outlineWidth = prLayoutUnitFromPx(2);
    decoration.outlineOffset = prLayoutUnitFromPx(1);
    decoration.outlineColor = prColor16FromColor(PrColor{0, 0, 1, 1});
    f.element(root, box, &decoration);
    f.layout(px(40, 40));
    Array<uint8_t> pixels = render(f.tree, 40, 40);
    CHECK(pixel(pixels, 40, 20, 20) == "255 0 0 255");
    // The padding is not painted, nor is the gap that the offset leaves; the outline is.
    CHECK(pixel(pixels, 40, 12, 20) == "0 0 0 0");
    CHECK(pixel(pixels, 40, 9, 20) == "0 0 0 0");
    CHECK(pixel(pixels, 40, 7, 20) == "0 0 255 255");
    CHECK(pixel(pixels, 40, 4, 20) == "0 0 0 0");
    CHECK(verified(f.tree));
}

TEST_CASE("an outline paints over the content in flow of its stacking context and under the boxes of its list") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    // A box 40 by 40 whose outline, 4px wide, is offset 10px into its border box: from 6 to 10 on each side.
    PrLayoutBoxStyle outlined = block(40);
    outlined.width = prLayoutLengthPx(40);
    PrLayoutDecorationStyle decoration = prLayoutDecorationStyleDefault();
    decoration.outlineStyle = PrDrawBorderStyle_Solid;
    decoration.outlineWidth = prLayoutUnitFromPx(4);
    decoration.outlineOffset = prLayoutUnitFromPx(-10);
    decoration.outlineColor = prColor16FromColor(PrColor{0, 0, 1, 1});
    PrLayoutNode box = f.element(root, outlined, &decoration);
    // A child in flow fills the box red, and a later sibling in flow is pulled up over its bottom half in green.
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    PrLayoutBoxStyle child = block(40);
    f.element(box, child, &red);
    PrLayoutBoxStyle sibling = block(20);
    sibling.width = prLayoutLengthPx(40);
    sibling.margin[PrRectSide_Top] = prLayoutLengthPx(-20);
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    f.element(root, sibling, &green);
    f.layout(px(60, 60));
    Array<uint8_t> pixels = render(f.tree, 60, 60);
    // The outline is over the child and over the later sibling, both in flow.
    CHECK(pixel(pixels, 60, 8, 15) == "0 0 255 255");
    CHECK(pixel(pixels, 60, 8, 25) == "0 0 255 255");
    CHECK(pixel(pixels, 60, 20, 15) == "255 0 0 255");
    CHECK(pixel(pixels, 60, 20, 25) == "0 255 0 255");
    CHECK(verified(f.tree));

    // A positioned child, which its stacking context's list paints, covers the outline.
    PrLayoutDecorationStyle yellow = background(PrColor{1, 1, 0, 1});
    f.element(box, placedAt(0, 0, 40, 40), &yellow);
    f.layout(px(60, 60));
    pixels = render(f.tree, 60, 60);
    CHECK(pixel(pixels, 60, 8, 15) == "255 255 0 255");
    CHECK(verified(f.tree));
}

TEST_CASE("only the boxes on the way to an outline lead to it, and a stacking context's outlines share one segment") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutDecorationStyle outlined = prLayoutDecorationStyleDefault();
    outlined.outlineStyle = PrDrawBorderStyle_Solid;
    outlined.outlineWidth = prLayoutUnitFromPx(2);
    outlined.outlineColor = prColor16FromColor(PrColor{0, 0, 1, 1});
    PrLayoutNode leading = f.element(root, block());
    PrLayoutNode first = f.element(leading, inlineBox(), &outlined);
    f.text(first, "a");
    PrLayoutNode second = f.element(leading, inlineBox(), &outlined);
    f.text(second, "b");
    PrLayoutNode plain = f.element(root, block());
    PrLayoutNode inner = f.element(plain, block(10));
    f.layout(px(60, 60));
    renderPaint(f.tree, 60, 60);
    const LayoutTree* t = f.tree;
    auto leads = [&](PrLayoutNode node) { return layoutTreeNode(t, layoutNodeIndex(t, node)).leadsOutline; };
    CHECK(leads(root));
    CHECK(leads(leading));
    CHECK(leads(first));
    CHECK(leads(second));
    CHECK(!leads(plain));
    CHECK(!leads(inner));
    // Both outlines, on one line, are in the root's chunk, in one batch of outlines.
    const LayoutPaintChunk& chunk = *t->paint.byNode.data[layoutNodeIndex(t, root)];
    CHECK(outlineBatches(prDrawPictureItems(chunk.content)) == 1);
    CHECK(verified(f.tree));

    // An outline set later leads its ancestors to it.
    prLayoutNodeSetStyle(f.tree, inner, f.style(block(10), &outlined));
    f.layout(px(60, 60));
    renderPaint(f.tree, 60, 60);
    CHECK(leads(plain));
    CHECK(verified(f.tree));
}

TEST_CASE("each line of an inline box whose background text clips is masked by the text of its line") {
    Fixture f;
    PrLayoutBoxStyle narrow = block();
    narrow.width = prLayoutLengthPx(40);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, narrow);
    PrLayoutDecorationStyle clipped = prLayoutDecorationStyleDefault();
    clipped.background = prColor16FromColor(PrColor{0, 0, 1, 1});
    clipped.backgroundClip = PrLayoutBackgroundClip_Text;
    PrLayoutNode span = f.element(root, inlineBox(), &clipped);
    f.text(span, "ab ab ab ab ab ab");
    f.layout(px(60, 100));
    REQUIRE(prLayoutNodeBoxes(f.tree, span, PrLayoutCoordinates_Viewport, nullptr, 0) > 1);
    Array<uint8_t> pixels = render(f.tree, 60, 100);
    // Each line shows blue through its glyphs, which paint black over it: their antialiased edges are bluer than they
    // are red.
    uint32_t lines = prLayoutNodeBoxes(f.tree, span, PrLayoutCoordinates_Viewport, nullptr, 0);
    PrLayoutRect boxes[8] = {};
    REQUIRE(lines <= 8);
    prLayoutNodeBoxes(f.tree, span, PrLayoutCoordinates_Viewport, boxes, lines);
    for (uint32_t i = 0; i < lines; ++i) {
        PrRect box = prLayoutRectToPx(boxes[i]);
        bool blue = false;
        for (uint32_t y = uint32_t(box.top); y < uint32_t(box.bottom) && y < 100; ++y) {
            for (uint32_t x = uint32_t(box.left); x < uint32_t(box.right) && x < 60; ++x)
                blue = blue || pixels[(y * 60 + x) * 4 + 2] > pixels[(y * 60 + x) * 4] + 20;
        }
        CHECK(blue);
    }
    CHECK(verified(f.tree));
}

TEST_CASE("an outer shadow paints outside the border box and beneath it, and an inset shadow inside the padding box") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    // A box 20 by 20 at 10,10, filled red, with a hard blue shadow 4px out on every side and a hard green inset shadow
    // 3px in.
    PrLayoutBoxStyle box = block();
    box.width = prLayoutLengthPx(20);
    box.height = prLayoutLengthPx(20);
    for (uint32_t side = 0; side < PrRectSide_Count; ++side)
        box.margin[side] = prLayoutLengthPx(10);
    PrLayoutDecorationStyle decoration = background(PrColor{1, 0, 0, 1});
    PrLayoutShadow shadows[] = {
        PrLayoutShadow{.spread = 4, .color = prColor16FromColor(PrColor{0, 0, 1, 1})},
        PrLayoutShadow{.spread = 3, .color = prColor16FromColor(PrColor{0, 1, 0, 1}), .inset = true},
    };
    decoration.shadows = prLayoutShadowIntern(f.tree, shadows, 2);
    REQUIRE(prLayoutShadowCount(f.tree, decoration.shadows) == 2);
    CHECK(prLayoutShadowAt(f.tree, decoration.shadows, 1).inset);
    f.element(root, box, &decoration);
    f.layout(px(40, 40));
    Array<uint8_t> pixels = render(f.tree, 40, 40);
    CHECK(pixel(pixels, 40, 20, 20) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 11, 20) == "0 255 0 255");
    CHECK(pixel(pixels, 40, 8, 20) == "0 0 255 255");
    CHECK(pixel(pixels, 40, 4, 20) == "0 0 0 0");
    CHECK(verified(f.tree));
}

TEST_CASE("a background layer fixed to the viewport stays with it as its box scrolls, and fills a new viewport") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle scroller = block(40);
    scroller.width = prLayoutLengthPx(20);
    scroller.overflowX = PrLayoutOverflow_Hidden;
    scroller.overflowY = PrLayoutOverflow_Scroll;
    PrLayoutNode box = f.element(root, scroller);
    // Red over the viewport's top half and blue over its bottom half, wherever the box that paints it is.
    PrLayoutColorStop stops[] = {
        colorStop(PrColor{1, 0, 0, 1}, prLayoutLengthPercent(50)),
        colorStop(PrColor{0, 0, 1, 1}, prLayoutLengthPercent(50)),
    };
    PrLayoutBackgroundLayer layer = gradientLayer(stops, 2);
    layer.attachment = PrLayoutBackgroundAttachment_Fixed;
    backgroundBox(f, box, 20, 100, &layer, 1);
    f.layout(px(20, 40));
    Array<uint8_t> pixels = render(f.tree, 20, 40);
    CHECK(pixel(pixels, 20, 10, 10) == "255 0 0 255");
    CHECK(pixel(pixels, 20, 10, 30) == "0 0 255 255");
    // Scrolled, the box moves and the layer does not.
    prLayoutNodeSetScroll(f.tree, box, scrollPx(0, 30));
    pixels = render(f.tree, 20, 40);
    CHECK(pixel(pixels, 20, 10, 10) == "255 0 0 255");
    CHECK(pixel(pixels, 20, 10, 30) == "0 0 255 255");
    // A smaller viewport records the layer again in its extent.
    f.layout(px(20, 20));
    pixels = render(f.tree, 20, 20);
    CHECK(pixel(pixels, 20, 10, 5) == "255 0 0 255");
    CHECK(pixel(pixels, 20, 10, 15) == "0 0 255 255");
    CHECK(verified(f.tree));
}

TEST_CASE("a background layer fixed to the viewport scrolls with its box under a transform") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle scroller = block(40);
    scroller.width = prLayoutLengthPx(20);
    scroller.overflowX = PrLayoutOverflow_Hidden;
    scroller.overflowY = PrLayoutOverflow_Scroll;
    scroller.transformed = true;
    PrLayoutNode box = f.element(root, scroller);
    PrLayoutColorStop stops[] = {
        colorStop(PrColor{1, 0, 0, 1}, prLayoutLengthPercent(50)),
        colorStop(PrColor{0, 0, 1, 1}, prLayoutLengthPercent(50)),
    };
    PrLayoutBackgroundLayer layer = gradientLayer(stops, 2);
    layer.attachment = PrLayoutBackgroundAttachment_Fixed;
    backgroundBox(f, box, 20, 100, &layer, 1);
    f.layout(px(20, 40));
    // Placed as a scrolling layer is, in its box 100 tall, whose top half is red.
    prLayoutNodeSetScroll(f.tree, box, scrollPx(0, 40));
    Array<uint8_t> pixels = render(f.tree, 20, 40);
    CHECK(pixel(pixels, 20, 10, 5) == "255 0 0 255");
    CHECK(pixel(pixels, 20, 10, 15) == "0 0 255 255");
    CHECK(verified(f.tree));
}

TEST_CASE("background layers intern by value, and a layout frees the layers that no group names") {
    Fixture f;
    PrLayoutColorStop stops[] = {colorStop(PrColor{1, 0, 0, 1}), colorStop(PrColor{0, 0, 1, 1})};
    PrLayoutColorStop copy[] = {stops[0], stops[1]};
    PrLayoutBackgroundLayer layer = gradientLayer(stops, 2);
    PrLayoutBackgroundLayer same = gradientLayer(copy, 2);
    PrLayoutBackgroundIndex index = prLayoutBackgroundIntern(f.tree, &layer, 1);
    CHECK(index != kPrLayoutBackgroundNone);
    CHECK(prLayoutBackgroundIntern(f.tree, &same, 1) == index);
    CHECK(prLayoutBackgroundIntern(f.tree, &layer, 0) == kPrLayoutBackgroundNone);
    copy[1] = colorStop(PrColor{0, 1, 0, 1});
    CHECK(prLayoutBackgroundIntern(f.tree, &same, 1) != index);
    // The tree keeps its own copy of the stops.
    stops[0] = colorStop(PrColor{0, 0, 0, 1});
    CHECK(prLayoutBackgroundLayer(f.tree, index, 0).gradient.stops[0].color.r == PR_COLOR16(1, 0, 0, 1).r);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBackgroundLayer named = gradientLayer(copy, 2);
    backgroundBox(f, root, 10, 10, &named, 1);
    f.layout(px(40, 40));
    CHECK(verified(f.tree));
}

TEST_CASE("a linear gradient runs along its line, which a corner points") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutColorStop stops[] = {
        colorStop(PrColor{1, 0, 0, 1}, prLayoutLengthPercent(50)),
        colorStop(PrColor{0, 0, 1, 1}, prLayoutLengthPercent(50)),
    };
    // To the right, with a hard edge at the middle.
    PrLayoutBackgroundLayer right = gradientLayer(stops, 2);
    right.gradient.angle = 90;
    backgroundBox(f, root, 40, 10, &right, 1);
    // To the bottom right of a square, whose line is its diagonal: the edge runs from the top right corner.
    PrLayoutBackgroundLayer corner = gradientLayer(stops, 2);
    corner.gradient.corner = PrLayoutGradientCorner_BottomRight;
    backgroundBox(f, root, 20, 20, &corner, 1);
    f.layout(px(40, 40));
    Array<uint8_t> pixels = render(f.tree, 40, 40);
    CHECK(pixel(pixels, 40, 18, 5) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 22, 5) == "0 0 255 255");
    CHECK(pixel(pixels, 40, 3, 13) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 17, 27) == "0 0 255 255");
    CHECK(verified(f.tree));
}

TEST_CASE("color stops without positions spread evenly, and a stop before an earlier one moves to it") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    // red, lime, blue 50%, white 10%: lime at 25%, and white at 50% beside blue.
    PrLayoutColorStop stops[] = {
        colorStop(PrColor{1, 0, 0, 1}), colorStop(PrColor{0, 1, 0, 1}),
        colorStop(PrColor{0, 0, 1, 1}, prLayoutLengthPercent(50)),
        colorStop(PrColor{1, 1, 1, 1}, prLayoutLengthPercent(10)),
    };
    PrLayoutBackgroundLayer layer = gradientLayer(stops, 4);
    layer.gradient.angle = 90;
    backgroundBox(f, root, 40, 10, &layer, 1);
    f.layout(px(40, 40));
    Array<uint8_t> pixels = render(f.tree, 40, 40);
    // Lime at 10px, a quarter of the way.
    CHECK(pixels[(5 * 40 + 10) * 4 + 1] > 230);
    CHECK(pixels[(5 * 40 + 10) * 4] < 20);
    CHECK(pixel(pixels, 40, 19, 5) != "255 255 255 255");
    CHECK(pixel(pixels, 40, 21, 5) == "255 255 255 255");
    CHECK(pixel(pixels, 40, 38, 5) == "255 255 255 255");
}

TEST_CASE("a background image is sized, positioned and repeated in its positioning area") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutColorStop stops[] = {colorStop(PrColor{1, 0, 0, 1}), colorStop(PrColor{1, 0, 0, 1})};
    // A 10px red square at the bottom right, once, over a blue background.
    PrLayoutBackgroundLayer corner = gradientLayer(stops, 2);
    corner.sizeX = prLayoutLengthPx(10);
    corner.sizeY = prLayoutLengthPx(10);
    corner.positionX = prLayoutLengthPercent(100);
    corner.positionY = prLayoutLengthPercent(100);
    corner.repeatX = PrLayoutBackgroundRepeat_NoRepeat;
    corner.repeatY = PrLayoutBackgroundRepeat_NoRepeat;
    backgroundBox(f, root, 40, 20, &corner, 1, PrColor{0, 0, 1, 1});
    // Squares of 10px repeated across only, with a gap: 5px at 0, 15, 25 and 35... each its own tile.
    PrLayoutBackgroundLayer row = corner;
    row.positionX = prLayoutLengthPx(0);
    row.positionY = prLayoutLengthPx(0);
    row.sizeX = prLayoutLengthPx(5);
    row.sizeY = prLayoutLengthPx(5);
    row.repeatX = PrLayoutBackgroundRepeat_Space;
    backgroundBox(f, root, 40, 20, &row, 1, PrColor{0, 0, 1, 1});
    f.layout(px(40, 40));
    Array<uint8_t> pixels = render(f.tree, 40, 40);
    CHECK(pixel(pixels, 40, 35, 15) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 25, 15) == "0 0 255 255");
    CHECK(pixel(pixels, 40, 35, 5) == "0 0 255 255");
    // Eight copies of 5px fit in 40px exactly, so space leaves no gap; the row is red, and below it blue.
    CHECK(pixel(pixels, 40, 2, 22) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 37, 22) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 20, 30) == "0 0 255 255");
    CHECK(verified(f.tree));
}

TEST_CASE("space spreads whole copies, and round scales them to fill the area") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutColorStop stops[] = {colorStop(PrColor{1, 0, 0, 1}), colorStop(PrColor{1, 0, 0, 1})};
    // 12px squares in 40px: space fits three, with gaps of 2px; round fits three of 13.33px.
    PrLayoutBackgroundLayer spaced = gradientLayer(stops, 2);
    spaced.sizeX = prLayoutLengthPx(12);
    spaced.sizeY = prLayoutLengthPx(10);
    spaced.repeatX = PrLayoutBackgroundRepeat_Space;
    spaced.repeatY = PrLayoutBackgroundRepeat_NoRepeat;
    backgroundBox(f, root, 40, 10, &spaced, 1, PrColor{0, 0, 1, 1});
    PrLayoutBackgroundLayer rounded = spaced;
    rounded.repeatX = PrLayoutBackgroundRepeat_Round;
    // Half red, half blue in each copy, to see the copies' width.
    PrLayoutColorStop halves[] = {
        colorStop(PrColor{1, 0, 0, 1}, prLayoutLengthPercent(50)),
        colorStop(PrColor{0, 1, 0, 1}, prLayoutLengthPercent(50)),
    };
    rounded.gradient.stops = halves;
    rounded.gradient.angle = 90;
    backgroundBox(f, root, 40, 10, &rounded, 1, PrColor{0, 0, 1, 1});
    f.layout(px(40, 40));
    Array<uint8_t> pixels = render(f.tree, 40, 40);
    CHECK(pixel(pixels, 40, 11, 5) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 13, 5) == "0 0 255 255");
    CHECK(pixel(pixels, 40, 15, 5) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 39, 5) == "255 0 0 255");
    // Copies 13.33px wide: green from 6.67 to 13.33, red from 13.33 to 20.
    CHECK(pixel(pixels, 40, 12, 15) == "0 255 0 255");
    CHECK(pixel(pixels, 40, 14, 15) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 39, 15) == "0 255 0 255");
}

TEST_CASE("a repeating conic gradient repeats its stops around the turn") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    // A checkerboard of 10px squares: white, then gray, a quarter turn each, from the top, repeated each half turn.
    PrLayoutColorStop stops[] = {
        colorStop(PrColor{1, 1, 1, 1}, prLayoutLengthPercent(0)),
        colorStop(PrColor{1, 1, 1, 1}, prLayoutLengthPercent(25)),
        colorStop(PrColor{0, 0, 0, 1}, prLayoutLengthPercent(0)),
        colorStop(PrColor{0, 0, 0, 1}, prLayoutLengthPercent(50)),
    };
    PrLayoutBackgroundLayer layer = gradientLayer(stops, 4);
    layer.gradient.kind = PrLayoutGradientKind_Conic;
    layer.gradient.angle = 0;
    layer.gradient.repeating = true;
    layer.sizeX = prLayoutLengthPx(20);
    layer.sizeY = prLayoutLengthPx(20);
    backgroundBox(f, root, 40, 40, &layer, 1);
    f.layout(px(40, 40));
    Array<uint8_t> pixels = render(f.tree, 40, 40);
    CHECK(pixel(pixels, 40, 15, 5) == "255 255 255 255");
    CHECK(pixel(pixels, 40, 15, 15) == "0 0 0 255");
    CHECK(pixel(pixels, 40, 5, 15) == "255 255 255 255");
    CHECK(pixel(pixels, 40, 5, 5) == "0 0 0 255");
    CHECK(pixel(pixels, 40, 25, 5) == "0 0 0 255");
    CHECK(pixel(pixels, 40, 35, 25) == "255 255 255 255");
}

TEST_CASE("a radial gradient's ellipse meets the farthest corner by default") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutColorStop stops[] = {
        colorStop(PrColor{1, 0, 0, 1}, prLayoutLengthPercent(70)),
        colorStop(PrColor{0, 0, 1, 1}, prLayoutLengthPercent(70)),
    };
    PrLayoutBackgroundLayer layer = gradientLayer(stops, 2);
    layer.gradient.kind = PrLayoutGradientKind_Radial;
    backgroundBox(f, root, 40, 20, &layer, 1);
    PrLayoutBackgroundLayer circle = layer;
    circle.gradient.shape = PrLayoutRadialShape_Circle;
    circle.gradient.extent = PrLayoutRadialExtent_Radii;
    circle.gradient.radiusX = prLayoutLengthPx(10);
    backgroundBox(f, root, 40, 20, &circle, 1);
    f.layout(px(40, 40));
    Array<uint8_t> pixels = render(f.tree, 40, 40);
    // The ellipse through the corners has radii of 20 and 10 times the square root of 2, so 70% of it reaches about
    // 19.8px across and 9.9px down.
    CHECK(pixel(pixels, 40, 38, 10) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 39, 1) == "0 0 255 255");
    CHECK(pixel(pixels, 40, 20, 1) == "255 0 0 255");
    // The circle's 70% is 7px.
    CHECK(pixel(pixels, 40, 26, 30) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 28, 30) == "0 0 255 255");
}

TEST_CASE("the root's background layers cover the canvas, placed by the root's box") {
    Fixture f;
    PrLayoutColorStop stops[] = {colorStop(PrColor{1, 0, 0, 1}), colorStop(PrColor{1, 0, 0, 1})};
    PrLayoutBackgroundLayer layer = gradientLayer(stops, 2);
    layer.sizeX = prLayoutLengthPx(10);
    layer.sizeY = prLayoutLengthPx(10);
    layer.repeatY = PrLayoutBackgroundRepeat_NoRepeat;
    PrLayoutBoxStyle box = block();
    box.height = prLayoutLengthPx(10);
    box.margin[PrRectSide_Top] = prLayoutLengthPx(20);
    PrLayoutDecorationStyle decoration = background(PrColor{0, 0, 1, 1});
    decoration.backgroundLayers = prLayoutBackgroundIntern(f.tree, &layer, 1);
    f.element(kPrLayoutNodeNone, box, &decoration);
    f.layout(px(40, 40));
    Array<uint8_t> pixels = render(f.tree, 40, 40);
    // The row of squares is at the root's top, past which the color covers the canvas.
    CHECK(pixel(pixels, 40, 35, 25) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 35, 5) == "0 0 255 255");
    CHECK(pixel(pixels, 40, 35, 35) == "0 0 255 255");
    CHECK(verified(f.tree));
}

TEST_CASE("an image background repeats its texels at its natural size") {
    Fixture f;
    const uint8_t texels[8] = {255, 0, 0, 255, 0, 0, 255, 255};
    const PrTextureSource* image =
        prTextureSourceCreateCopy(PrPixelView{texels, 8, {2, 1}}, PrPixelFormat_Rgba8, PrTextureAlpha_Straight);
    PrLayoutBackgroundLayer layer = prLayoutBackgroundLayerDefault();
    layer.kind = PrLayoutImageKind_Image;
    layer.image = image;
    layer.rendering = PrLayoutImageRendering_Pixelated;
    layer.natural = natural(20, 10);
    layer.repeatY = PrLayoutBackgroundRepeat_NoRepeat;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    backgroundBox(f, root, 40, 20, &layer, 1);
    prTextureSourceRelease(image);
    f.layout(px(40, 40));
    Array<uint8_t> pixels = render(f.tree, 40, 40);
    CHECK(pixel(pixels, 40, 5, 5) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 15, 5) == "0 0 255 255");
    CHECK(pixel(pixels, 40, 25, 5) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 35, 5) == "0 0 255 255");
    CHECK(pixel(pixels, 40, 5, 15) == "0 0 0 0");
    CHECK(verified(f.tree));
}

TEST_CASE("an inline replaced box with effects paints whole, as a layer of its own") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle inlineBox = prLayoutBoxStyleDefault();
    inlineBox.display = PrLayoutDisplay_Inline;
    PrLayoutEffectStyle scaled = prLayoutEffectStyleDefault();
    scaled.transform = prLayoutTransformFromAffine2(prAffine2Scale(PrVec2{2, 2}));
    scaled.originX = prLayoutLengthPx(0);
    scaled.originY = prLayoutLengthPx(0);
    PrLayoutNode image = prLayoutNodeCreateReplaced(f.tree, root, f.style(inlineBox, nullptr, &scaled));
    prLayoutNodeSetNaturalSize(f.tree, image, natural(10, 10));
    PrLayoutContent red = solid(PrColor{1, 0, 0, 1}, 10, 10);
    prLayoutNodeSetContent(f.tree, image, &red);
    prDrawPictureRelease(red.picture);
    f.layout(px(40, 40));
    const PrLayoutScene* scene = prLayoutTreeScene(f.tree);
    CHECK(prLayoutSceneHasLayer(scene, image));
    prLayoutSceneRelease(scene);
    // The box is 10 by 10 on its line, drawn twice that.
    Array<uint8_t> pixels = render(f.tree, 40, 40);
    CHECK(pixel(pixels, 40, 15, 15) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 25, 25) == "0 0 0 0");
    CHECK(verified(f.tree));
}

TEST_CASE("a painter draws a replaced box's content for its content box's size, which the tree keeps") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle box = block();
    box.width = prLayoutLengthPx(40);
    box.height = prLayoutLengthPx(20);
    PrLayoutNode node = replaced(f, root, box, prLayoutNaturalSizeNone());
    // It fills the left half of whatever box it is given, and counts its calls.
    struct Painted {
        uint32_t calls = 0;
        PrVec2 extent{};
    } painted;
    PrLayoutContent content{};
    content.kind = PrLayoutContentKind_Painter;
    content.painter.paint = [](void* PR_NULLABLE context, PrVec2 extent, PrDrawRecorder* recorder) {
        Painted* p = static_cast<Painted*>(context);
        ++p->calls;
        p->extent = extent;
        prDrawShape(recorder, prDrawGeometryRect(PrRect{0, 0, extent.x / 2, extent.y}), {.color = PrColor{0, 1, 0, 1}});
    };
    content.painter.context = &painted;
    prLayoutNodeSetContent(f.tree, node, &content);
    f.layout(px(40, 40));
    Array<uint8_t> pixels = render(f.tree, 40, 40);
    CHECK(painted.calls == 1);
    CHECK(painted.extent.x == 40.0f);
    CHECK(painted.extent.y == 20.0f);
    CHECK(pixel(pixels, 40, 10, 10) == "0 255 0 255");
    CHECK(pixel(pixels, 40, 30, 10) == "0 0 0 0");

    // Painting again keeps what it drew, and a new size draws again.
    render(f.tree, 40, 40);
    CHECK(painted.calls == 1);
    box.width = prLayoutLengthPx(20);
    prLayoutNodeSetStyle(f.tree, node, f.style(box));
    f.layout(px(40, 40));
    pixels = render(f.tree, 40, 40);
    CHECK(painted.calls == 2);
    CHECK(pixel(pixels, 40, 15, 10) == "0 0 0 0");

    // Invalidating draws again at the next paint, and lays out nothing.
    prLayoutNodeInvalidateContent(f.tree, node);
    f.layout(px(40, 40));
    CHECK(prLayoutTreeStats(f.tree).blocksLaidOut == 0);
    render(f.tree, 40, 40);
    CHECK(painted.calls == 3);
    // Verifying the tree's caches draws again from scratch, and finds the same drawing.
    CHECK(verified(f.tree));
}

TEST_CASE("a painter whose revision changes draws again where the tree draws it, and nowhere else") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    // It fills what it is given green at even revisions and blue at odd ones, and counts its calls.
    struct Animated {
        uint64_t revision = 0;
        uint32_t calls = 0;
    } animated;
    PrLayoutPainter painter{};
    painter.context = &animated;
    painter.paint = [](void* PR_NULLABLE context, PrVec2 extent, PrDrawRecorder* recorder) {
        Animated* a = static_cast<Animated*>(context);
        ++a->calls;
        PrColor color = a->revision % 2 == 0 ? PrColor{0, 1, 0, 1} : PrColor{0, 0, 1, 1};
        prDrawShape(recorder, prDrawGeometryRect(PrRect{0, 0, extent.x, extent.y}), {.color = color});
    };
    painter.revision = [](void* PR_NULLABLE context) { return static_cast<Animated*>(context)->revision; };
    PrLayoutBoxStyle box = block();
    box.width = prLayoutLengthPx(20);
    box.height = prLayoutLengthPx(20);
    PrLayoutNode image = replaced(f, root, box, prLayoutNaturalSizeNone());
    PrLayoutContent content{};
    content.kind = PrLayoutContentKind_Painter;
    content.painter = painter;
    prLayoutNodeSetContent(f.tree, image, &content);
    PrLayoutBackgroundLayer layer = prLayoutBackgroundLayerDefault();
    layer.kind = PrLayoutImageKind_Painter;
    layer.painter = painter;
    PrLayoutDecorationStyle decoration = prLayoutDecorationStyleDefault();
    decoration.backgroundLayers = prLayoutBackgroundIntern(f.tree, &layer, 1);
    f.element(root, box, &decoration);
    PrLayoutDecorationStyle red = prLayoutDecorationStyleDefault();
    red.background = PR_COLOR16(1, 0, 0, 1);
    f.element(root, box, &red);
    f.layout(px(20, 60));
    Array<uint8_t> pixels = render(f.tree, 20, 60);
    CHECK(pixel(pixels, 20, 10, 10) == "0 255 0 255");
    CHECK(pixel(pixels, 20, 10, 30) == "0 255 0 255");
    uint32_t calls = animated.calls;

    // The tree notes the revisions that it draws at, and draws nothing again until one changes.
    CHECK_FALSE(prLayoutTreeRepaintPainters(f.tree));
    CHECK_FALSE(prLayoutTreeRepaintPainters(f.tree));
    f.layout(px(20, 60));
    render(f.tree, 20, 60);
    CHECK(animated.calls == calls);

    // A new revision redraws both boxes that show the painter, and lays out nothing.
    animated.revision = 1;
    CHECK(prLayoutTreeRepaintPainters(f.tree));
    f.layout(px(20, 60));
    CHECK(prLayoutTreeStats(f.tree).blocksLaidOut == 0);
    pixels = render(f.tree, 20, 60);
    CHECK(animated.calls == calls + 2);
    CHECK(pixel(pixels, 20, 10, 10) == "0 0 255 255");
    CHECK(pixel(pixels, 20, 10, 30) == "0 0 255 255");
    CHECK(pixel(pixels, 20, 10, 50) == "255 0 0 255");
    CHECK_FALSE(prLayoutTreeRepaintPainters(f.tree));
    CHECK(verified(f.tree));
}

TEST_CASE("a background's painter keeps its drawing while its box records again, and boxes of one size share it") {
    CountedPainter counted;
    {
        Fixture f;
        // The tree draws from the cache that render() gives it, since another cache would draw the painter again.
        prLayoutTreeSetTextures(f.tree, harnessMemoryTextures());
        PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
        PrLayoutBackgroundLayer layer = painterLayer(counted.painter(true, false));
        PrLayoutNode first = backgroundBox(f, root, 10, 10, &layer, 1);
        backgroundBox(f, root, 10, 10, &layer, 1);
        backgroundBox(f, root, 20, 10, &layer, 1);
        f.layout(px(20, 30));
        Array<uint64_t> ids = paintedSources(f.tree);
        REQUIRE(ids.count() == 3);
        CHECK(ids[0] == ids[1]);
        CHECK(ids[0] != ids[2]);
        CHECK(counted.calls == 2);

        // A change to the box that leaves its background as it was records the box again, with the same drawing.
        PrLayoutBoxStyle box = block();
        box.width = prLayoutLengthPx(10);
        box.height = prLayoutLengthPx(10);
        PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
        red.backgroundLayers = prLayoutBackgroundIntern(f.tree, &layer, 1);
        prLayoutNodeSetStyle(f.tree, first, f.style(box, &red));
        f.layout(px(20, 30));
        CHECK(paintedSources(f.tree) == ids);
        CHECK(prLayoutTreeStats(f.tree).layersRecorded != 0);
        CHECK(counted.calls == 2);

        // So does a paint that records every box again.
        prLayoutTreeRepaint(f.tree);
        CHECK(paintedSources(f.tree) == ids);
        CHECK(counted.calls == 2);
        Array<uint8_t> pixels = render(f.tree, 20, 30);
        CHECK(pixel(pixels, 20, 5, 5) == "0 255 0 255");
        CHECK(pixel(pixels, 20, 15, 25) == "0 255 0 255");

        // Verification calls the painter again, finds the same drawing, and keeps the one it had.
        CHECK(verified(f.tree));
        CHECK(counted.calls > 2);
        prLayoutTreeRepaint(f.tree);
        CHECK(paintedSources(f.tree) == ids);
    }
    // The tree lets go of the painter's context once it is destroyed.
    CHECK(counted.references == 0);
}

TEST_CASE("a background's painter draws again when its revision or its size changes") {
    // The painters outlive the tree, which releases their contexts as it is destroyed.
    CountedPainter counted;
    Fixture f;
    prLayoutTreeSetTextures(f.tree, harnessMemoryTextures());
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBackgroundLayer layer = painterLayer(counted.painter(true, true));
    PrLayoutNode node = backgroundBox(f, root, 10, 10, &layer, 1);
    f.layout(px(20, 10));
    Array<uint64_t> ids = paintedSources(f.tree);
    REQUIRE(ids.count() == 1);

    // A new revision draws again, even if every box is recorded again for another reason as well.
    counted.revision = 1;
    CHECK(prLayoutTreeRepaintPainters(f.tree));
    prLayoutTreeRepaint(f.tree);
    Array<uint64_t> revised = paintedSources(f.tree);
    REQUIRE(revised.count() == 1);
    CHECK(revised[0] != ids[0]);
    CHECK(counted.calls == 2);
    Array<uint8_t> pixels = render(f.tree, 20, 10);
    CHECK(pixel(pixels, 20, 5, 5) == "0 0 255 255");
    prLayoutTreeRepaint(f.tree);
    CHECK(paintedSources(f.tree) == revised);

    // Another size draws again.
    PrLayoutBoxStyle box = block();
    box.width = prLayoutLengthPx(20);
    box.height = prLayoutLengthPx(10);
    PrLayoutDecorationStyle decoration = prLayoutDecorationStyleDefault();
    decoration.backgroundLayers = prLayoutBackgroundIntern(f.tree, &layer, 1);
    prLayoutNodeSetStyle(f.tree, node, f.style(box, &decoration));
    f.layout(px(20, 10));
    Array<uint64_t> wider = paintedSources(f.tree);
    REQUIRE(wider.count() == 1);
    CHECK(wider[0] != revised[0]);
    CHECK(counted.calls == 3);
    CHECK(verified(f.tree));
}

TEST_CASE("a background's painter draws again from another texture cache, or once its cache moves to another device") {
    // The painters outlive the tree, which releases their contexts as it is destroyed.
    CountedPainter counted;
    Fixture f;
    PrTextureCache* cache = harnessTextureCacheCreate(harnessMemoryDevice());
    prLayoutTreeSetTextures(f.tree, cache);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBackgroundLayer layer = painterLayer(counted.painter(true, false));
    backgroundBox(f, root, 10, 10, &layer, 1);
    f.layout(px(10, 10));
    Array<uint64_t> ids = paintedSources(f.tree);
    REQUIRE(ids.count() == 1);
    CHECK(counted.calls == 1);

    prTextureCacheSetDevice(cache, nullptr);
    prTextureCacheSetDevice(cache, harnessMemoryDevice());
    Array<uint64_t> moved = paintedSources(f.tree);
    REQUIRE(moved.count() == 1);
    CHECK(moved[0] != ids[0]);
    CHECK(counted.calls == 2);

    PrTextureCache* other = harnessTextureCacheCreate(harnessMemoryDevice());
    prLayoutTreeSetTextures(f.tree, other);
    Array<uint64_t> again = paintedSources(f.tree);
    REQUIRE(again.count() == 1);
    CHECK(again[0] != moved[0]);
    CHECK(counted.calls == 3);
    prLayoutTreeSetTextures(f.tree, nullptr);
    prTextureCacheDestroy(other);
    prTextureCacheDestroy(cache);
}

TEST_CASE("a background's painter whose drawing awaits a texture is kept, and one that does not share its context is not") {
    // The painters outlive the tree, which releases their contexts as it is destroyed.
    CountedPainter awaiting;
    CountedPainter unshared;
    Fixture f;
    PrTextureCache* cache = harnessTextureCacheCreate(harnessMemoryDevice());
    prLayoutTreeSetTextures(f.tree, cache);
    LaterImage later;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    awaiting.cache = cache;
    awaiting.image = later.source({4, 4});
    PrLayoutBackgroundLayer shared = painterLayer(awaiting.painter(true, false));
    PrLayoutBackgroundLayer plain = painterLayer(unshared.painter(false, false));
    backgroundBox(f, root, 10, 10, &shared, 1);
    backgroundBox(f, root, 10, 10, &plain, 1);
    f.layout(px(10, 20));
    paintedSources(f.tree);
    CHECK(awaiting.calls == 1);
    CHECK(unshared.calls == 1);
    CHECK(prLayoutTreePaintsPending(f.tree));
    prLayoutTreeRepaint(f.tree);
    paintedSources(f.tree);
    CHECK(awaiting.calls == 1);
    CHECK(unshared.calls == 2);

    // The drawing draws the texture as it arrives, and is not recorded again.
    later.arrive();
    paintedSources(f.tree);
    CHECK(awaiting.calls == 1);
    CHECK(!prLayoutTreePaintsPending(f.tree));
    prLayoutTreeSetTextures(f.tree, nullptr);
    prTextureSourceRelease(awaiting.image);
    prTextureCacheDestroy(cache);
}

TEST_CASE("a kept drawing of a painter that no paint draws is dropped after a number of paints") {
    // The painters outlive the tree, which releases their contexts as it is destroyed.
    CountedPainter counted;
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBackgroundLayer layer = painterLayer(counted.painter(true, false));
    PrLayoutNode node = backgroundBox(f, root, 10, 10, &layer, 1);
    f.layout(px(10, 10));
    paintedSources(f.tree);
    prLayoutTreeErase(f.tree, node);
    f.layout(px(10, 10));
    paintedSources(f.tree);
    // Only the kept drawing still holds the painter.
    CHECK(counted.references == 1);
    for (uint32_t i = 0; i < kLayoutPainterMaxIdlePaints; ++i) {
        prLayoutTreeRepaint(f.tree);
        paintedSources(f.tree);
    }
    CHECK(counted.references == 0);
}

TEST_CASE("text decoration lines cross the text of a box and its inline content, but not an atomic inline's") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutDecorationStyle decorated = prLayoutDecorationStyleDefault();
    decorated.textDecorationLine = PrLayoutTextDecorationLine_Underline | PrLayoutTextDecorationLine_LineThrough;
    decorated.textDecorationColor = PR_COLOR16(1, 0, 0, 1);
    PrLayoutNode line = f.element(root, block(), &decorated);
    PrLayoutBoxStyle inlineBox = prLayoutBoxStyleDefault();
    inlineBox.display = PrLayoutDisplay_Inline;
    f.text(f.element(line, inlineBox), "Hello");
    PrLayoutBoxStyle atomic = prLayoutBoxStyleDefault();
    atomic.display = PrLayoutDisplay_InlineBlock;
    f.text(f.element(line, atomic), "World");
    f.layout(px(400, 100));
    Painting painted = paintTree(f.tree);
    bool glyphs = false;
    Array<DrawnDecoration> drawn;
    appendDecorations(painted.picture, glyphs, drawn);
    // The inline box's text has an underline before its glyphs, below the baseline, and a line through after them,
    // above it. The inline-block's text has none.
    REQUIRE(drawn.count() == 2);
    CHECK_FALSE(drawn[0].afterGlyphs);
    CHECK(drawn[1].afterGlyphs);
    CHECK(drawn[0].y > drawn[1].y);
    CHECK(drawn[0].length == doctest::Approx(drawn[1].length));
    CHECK(drawn[0].length > 0);
    CHECK(drawn[0].thickness >= 1);
    CHECK(verified(f.tree));
}

TEST_CASE("size containment gives a painter that measures its contained block size, and it still fills its line") {
    // Under contain: size, the box fills its 100px containing block as under inline-size containment, and takes 30px,
    // its contained height, in place of the 20px that its content would measure.
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutContent content{};
    content.kind = PrLayoutContentKind_Painter;
    content.painter.paint = [](void* PR_NULLABLE, PrVec2, PrDrawRecorder*) {};
    content.painter.measure = [](void* PR_NULLABLE, float inlineSize) { return 2000 / inlineSize; };
    PrLayoutNode nodes[2];
    for (int i = 0; i < 2; ++i) {
        PrLayoutBoxStyle box = block();
        box.display = PrLayoutDisplay_Block;
        box.containInline = 1;
        box.containBlock = i == 1;
        box.containIntrinsicHeight = prLayoutLengthPx(30);
        nodes[i] = replaced(f, root, box, prLayoutNaturalSizeNone());
        prLayoutNodeSetContent(f.tree, nodes[i], &content);
    }
    f.layout(px(100, 200));
    CHECK(verified(f.tree));
    CHECK(prRectWidth(f.bounds(nodes[0])) == 100);
    CHECK(prRectHeight(f.bounds(nodes[0])) == 20);
    CHECK(prRectWidth(f.bounds(nodes[1])) == 100);
    CHECK(prRectHeight(f.bounds(nodes[1])) == 30);
}

TEST_CASE("a change of a box's text decoration lines records again the text of the blocks in its flow") {
    // The text is in a block inside the decorated box, whose recording is cached apart from the box's own. An atomic
    // inline's text takes no lines from the box, and keeps its recording.
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = f.element(root, block());
    PrLayoutNode inner = f.element(box, block());
    f.text(inner, "Hello");
    PrLayoutBoxStyle atomic = prLayoutBoxStyleDefault();
    atomic.display = PrLayoutDisplay_InlineBlock;
    f.text(f.element(inner, atomic), "World");
    f.layout(px(400, 100));
    paintTree(f.tree);
    CHECK(verified(f.tree));
    PrLayoutDecorationStyle decorated = prLayoutDecorationStyleDefault();
    decorated.textDecorationLine = PrLayoutTextDecorationLine_Underline;
    decorated.textDecorationColor = PR_COLOR16(1, 0, 0, 1);
    prLayoutNodeSetStyle(f.tree, box, f.style(block(), &decorated));
    f.layout(px(400, 100));
    Painting underlined = paintTree(f.tree);
    CHECK(verified(f.tree));
    bool glyphs = false;
    Array<DrawnDecoration> drawn;
    appendDecorations(underlined.picture, glyphs, drawn);
    CHECK(drawn.count() == 1);
    // Another color, and then no lines.
    decorated.textDecorationColor = PR_COLOR16(0, 0, 1, 1);
    prLayoutNodeSetStyle(f.tree, box, f.style(block(), &decorated));
    f.layout(px(400, 100));
    paintTree(f.tree);
    CHECK(verified(f.tree));
    prLayoutNodeSetStyle(f.tree, box, f.style(block()));
    f.layout(px(400, 100));
    paintTree(f.tree);
    CHECK(verified(f.tree));
}

TEST_CASE("a painter that measures fills the inline size and takes the block size that it measures there") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    // Text of `area` px squared, as a document's: its height is its area over its width.
    struct Measured {
        float area = 2000;
        float width = 0;
    } measured;
    PrLayoutContent content{};
    content.kind = PrLayoutContentKind_Painter;
    content.painter.paint = [](void* PR_NULLABLE, PrVec2 extent, PrDrawRecorder* recorder) {
        prDrawShape(recorder, prDrawGeometryRect(PrRect{0, 0, extent.x, extent.y}), {.color = PrColor{0, 1, 0, 1}});
    };
    content.painter.measure = [](void* PR_NULLABLE context, float inlineSize) {
        Measured* m = static_cast<Measured*>(context);
        m->width = inlineSize;
        return m->area / inlineSize;
    };
    content.painter.context = &measured;
    PrLayoutBoxStyle box = block();
    box.display = PrLayoutDisplay_Block;
    PrLayoutNode node = replaced(f, root, box, prLayoutNaturalSizeNone());
    prLayoutNodeSetContent(f.tree, node, &content);
    PrLayoutNode after = f.element(root, block(10));
    f.layout(px(100, 200));
    auto bounds = [&](PrLayoutNode n) {
        return prLayoutRectToPx(prLayoutNodeBounds(f.tree, n, PrLayoutCoordinates_Layout));
    };
    CHECK(measured.width == 100.0f);
    CHECK(bounds(node).right == 100.0f);
    CHECK(bounds(node).bottom == 20.0f);
    CHECK(bounds(after).top == 20.0f);

    // A narrower containing block measures again, and a limit applies before the content measures.
    f.layout(px(50, 200));
    CHECK(bounds(node).bottom == 40.0f);
    box.maxWidth = prLayoutLengthPx(20);
    prLayoutNodeSetStyle(f.tree, node, f.style(box));
    f.layout(px(50, 200));
    CHECK(measured.width == 20.0f);
    CHECK(bounds(node).bottom == 100.0f);

    // Content at a new revision that measures differently lays the box out again.
    measured.area = 1000;
    content.revision = 1;
    prLayoutNodeSetContent(f.tree, node, &content);
    f.layout(px(50, 200));
    CHECK(bounds(node).bottom == 50.0f);
    CHECK(bounds(after).top == 50.0f);
    CHECK(verified(f.tree));
}

TEST_CASE("a root other than the viewport's is laid out in a containing block of its extent, which holds its boxes") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block(10));
    PrLayoutBoxStyle whole = block();
    whole.height = prLayoutLengthPercent(100);
    PrLayoutNode other = f.element(kPrLayoutNodeNone, whole);
    f.root = root;
    PrLayoutBoxStyle half = block();
    half.height = prLayoutLengthPercent(50);
    PrLayoutNode child = f.element(other, half);
    PrLayoutBoxStyle corner = block(10);
    corner.width = prLayoutLengthPx(20);
    corner.position = PrLayoutPosition_Absolute;
    corner.inset[PrRectSide_Right] = prLayoutLengthPx(0);
    corner.inset[PrRectSide_Bottom] = prLayoutLengthPx(0);
    PrLayoutNode placed = f.element(other, corner);
    PrLayoutViewport viewport{.root = root, .extent = px(100, 100)};
    PrLayoutRoot others[1] = {{.node = other, .extent = px(60, 40)}};
    prLayoutTreeLayout(f.tree, &viewport, others, 1);
    auto bounds = [&](PrLayoutNode node) {
        return prLayoutRectToPx(prLayoutNodeBounds(f.tree, node, PrLayoutCoordinates_Layout));
    };
    // Percentages and insets are of the root's containing block, and geometry is measured from its top left.
    CHECK(bounds(child).right == 60.0f);
    CHECK(bounds(child).bottom == 20.0f);
    CHECK(bounds(placed).left == 40.0f);
    CHECK(bounds(placed).top == 30.0f);
    CHECK(prLayoutTreeRoot(f.tree) == root);
    CHECK(verified(f.tree));
    // The viewport shows its own root alone.
    CHECK(f.hit(PrVec2{50, 35}) == kPrLayoutNodeNone);

    // A change in the other root lays out that root again, and a new extent lays it out at that extent.
    others[0].extent = px(80, 40);
    prLayoutTreeLayout(f.tree, &viewport, others, 1);
    CHECK(bounds(child).right == 80.0f);
    CHECK(bounds(placed).left == 60.0f);
    CHECK(verified(f.tree));

    // A root that a layout is not given is laid out no more.
    prLayoutTreeLayout(f.tree, &viewport, nullptr, 0);
    CHECK(bounds(child).right == 0.0f);
    CHECK(verified(f.tree));
}

TEST_CASE("the top layer shows over the viewport's root in its order, and none of the root's effects applies to it") {
    Fixture f;
    // The root fades and moves what it holds, which the boxes of its list do not escape.
    PrLayoutEffectStyle effects = prLayoutEffectStyleDefault();
    effects.opacity = 0.5f;
    effects.transform = prLayoutTransformFromAffine2(prAffine2Translate(PrVec2{0, 20}));
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block(), nullptr, &effects);
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    PrLayoutDecorationStyle blue = background(PrColor{0, 0, 1, 1});
    PrLayoutNode content = f.element(root, block(10), &red);
    PrLayoutBoxStyle topmost = placedSquare(PrLayoutPosition_Absolute, 0, 0, 20);
    topmost.zIndexed = 1;
    PrLayoutEffectStyle raised = prLayoutEffectStyleDefault();
    raised.zIndex = INT32_MAX;
    f.element(root, topmost, &red, &raised);
    PrLayoutNode a = f.element(kPrLayoutNodeNone, placedSquare(PrLayoutPosition_Absolute, 0, 0, 10), &green);
    PrLayoutNode b = f.element(kPrLayoutNodeNone, placedSquare(PrLayoutPosition_Fixed, 5, 0, 10), &blue);
    f.root = root;
    PrLayoutNode top[2] = {a, b};
    PrLayoutViewport viewport{.root = root, .extent = px(20, 40), .topLayer = top, .topLayerCount = 2};
    prLayoutTreeLayout(f.tree, &viewport, nullptr, 0);
    CHECK(verified(f.tree));
    // Each is laid out as a box out of flow in the initial containing block, and shows where it is laid out.
    checkRect(f.bounds(a), 0, 0, 10, 10);
    checkRect(f.bounds(b), 5, 0, 15, 10);
    checkRect(f.bounds(content), 0, 20, 20, 30);
    CHECK(prLayoutTreeRoot(f.tree) == root);
    Array<uint8_t> pixels = render(f.tree, 20, 40);
    CHECK(pixel(pixels, 20, 2, 2) == "0 255 0 255");
    CHECK(pixel(pixels, 20, 7, 2) == "0 0 255 255");
    CHECK(pixel(pixels, 20, 17, 2) == "0 0 0 0");
    // The root's own content is faded and moved, under the top layer, whatever its z-index.
    CHECK(pixel(pixels, 20, 17, 25) == pixel(pixels, 20, 17, 35));
    CHECK(pixel(pixels, 20, 17, 25) != "255 0 0 255");
    // Hit testing finds the last box of the top layer first, then the one before it. The moved root is not there.
    PrLayoutNode found[4]{};
    REQUIRE(prLayoutTreeHitTest(f.tree, px(7, 2), found, 4) == 2);
    CHECK(found[0] == b);
    CHECK(found[1] == a);
    CHECK(f.hit(PrVec2{2, 2}) == a);
    CHECK(f.hit(PrVec2{17, 25}) != a);
    const PrLayoutScene* scene = prLayoutTreeScene(f.tree);
    CHECK(prLayoutSceneHasLayer(scene, a));
    CHECK(prLayoutSceneHasLayer(scene, b));
    prLayoutSceneRelease(scene);

    // Its order is the order of the list, which a layout that changes nothing else shows.
    top[0] = b;
    top[1] = a;
    prLayoutTreeLayout(f.tree, &viewport, nullptr, 0);
    CHECK(verified(f.tree));
    CHECK(pixel(render(f.tree, 20, 40), 20, 7, 2) == "0 255 0 255");
    CHECK(f.hit(PrVec2{7, 2}) == a);

    // A box that a layout's top layer does not hold shows no more, and a box that becomes an embedded root shows only
    // where it is drawn.
    viewport.topLayerCount = 1;
    prLayoutTreeLayout(f.tree, &viewport, nullptr, 0);
    CHECK(verified(f.tree));
    CHECK(pixel(render(f.tree, 20, 40), 20, 2, 2) == "0 0 0 0");
    CHECK(f.hit(PrVec2{2, 2}) != a);
    viewport.topLayerCount = 0;
    PrLayoutRoot embedded{.node = b, .extent = px(20, 40)};
    prLayoutTreeLayout(f.tree, &viewport, &embedded, 1);
    CHECK(verified(f.tree));
    CHECK(pixel(render(f.tree, 20, 40), 20, 7, 2) == "0 0 0 0");
    CHECK(f.hit(PrVec2{7, 2}) != b);
}

TEST_CASE("a fixed box of the top layer stays in the viewport as it scrolls, and another scrolls with its content") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode tall = f.element(root, block(100));
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    PrLayoutDecorationStyle blue = background(PrColor{0, 0, 1, 1});
    PrLayoutNode a = f.element(kPrLayoutNodeNone, placedSquare(PrLayoutPosition_Absolute, 0, 0, 10), &green);
    // A fixed box that the absolute box does not hold is fixed to the viewport too.
    PrLayoutNode pinned = f.element(a, placedSquare(PrLayoutPosition_Fixed, 0, 30, 5), &blue);
    PrLayoutNode fixed = f.element(kPrLayoutNodeNone, placedSquare(PrLayoutPosition_Fixed, 10, 0, 10), &blue);
    f.root = root;
    PrLayoutNode top[2] = {a, fixed};
    PrLayoutViewport viewport{.root = root, .extent = px(20, 40), .topLayer = top, .topLayerCount = 2};
    prLayoutTreeLayout(f.tree, &viewport, nullptr, 0);
    render(f.tree, 20, 40);
    prLayoutNodeSetScroll(f.tree, kPrLayoutNodeNone, scrollPx(0, 20));
    Array<uint8_t> pixels = render(f.tree, 20, 40);
    CHECK(prLayoutTreeStats(f.tree).layersRecorded == 0);
    CHECK(verified(f.tree));
    // The absolute box scrolled out of view; the fixed box of the top layer and the fixed box in the other stay.
    CHECK(pixel(pixels, 20, 2, 2) == "0 0 0 0");
    CHECK(pixel(pixels, 20, 12, 2) == "0 0 255 255");
    CHECK(pixel(pixels, 20, 2, 32) == "0 0 255 255");
    checkRect(f.bounds(a), 0, -20, 10, -10);
    checkRect(f.bounds(fixed), 10, 0, 20, 10);
    checkRect(f.bounds(pinned), 0, 30, 5, 35);
    checkRect(prLayoutRectToPx(prLayoutNodeBounds(f.tree, a, PrLayoutCoordinates_Layout)), 0, 0, 10, 10);
    CHECK(prLayoutNodeFixedToViewport(f.tree, fixed));
    CHECK(prLayoutNodeFixedToViewport(f.tree, pinned));
    CHECK_FALSE(prLayoutNodeFixedToViewport(f.tree, a));
    CHECK(f.hit(PrVec2{12, 2}) == fixed);
    CHECK(f.hit(PrVec2{2, 2}) == tall);
    CHECK(f.hit(PrVec2{2, 32}) == pinned);
    prLayoutNodeSetScroll(f.tree, kPrLayoutNodeNone, scrollPx(0, 0));
    CHECK(f.hit(PrVec2{2, 2}) == a);
}

TEST_CASE("the viewport scrolls through a box of the top layer that is not fixed, which may give it scrollbars") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    f.element(root, block(10));
    PrLayoutNode a = f.element(kPrLayoutNodeNone, placedSquare(PrLayoutPosition_Absolute, 0, 50, 10));
    PrLayoutNode fixed = f.element(kPrLayoutNodeNone, placedSquare(PrLayoutPosition_Fixed, 0, 90, 10));
    f.root = root;
    PrLayoutNode top[2] = {a, fixed};
    PrLayoutViewport viewport{.root = root, .extent = px(20, 40), .topLayer = top, .topLayerCount = 2};
    prLayoutTreeLayout(f.tree, &viewport, nullptr, 0);
    CHECK(verified(f.tree));
    PrLayoutScrollInfo info{};
    REQUIRE(prLayoutNodeScrollInfo(f.tree, kPrLayoutNodeNone, &info));
    // The absolute box reaches 60px down, and the fixed box past it adds nothing.
    CHECK(float(prLayoutScrollRangeToPx(info.range).bottom) == 20.0f);
    CHECK(info.scrollbars == PrLayoutScrollFlag_Y);
    checkRect(f.bounds(a), 0, 50, 10, 60);
    // Without the box, nothing overflows the viewport.
    viewport.topLayer = &fixed;
    viewport.topLayerCount = 1;
    prLayoutTreeLayout(f.tree, &viewport, nullptr, 0);
    CHECK(verified(f.tree));
    REQUIRE(prLayoutNodeScrollInfo(f.tree, kPrLayoutNodeNone, &info));
    CHECK(float(prLayoutScrollRangeToPx(info.range).bottom) == 0.0f);
    CHECK(info.scrollbars == 0);
}

TEST_CASE("a box of the top layer's overflow is its own, and a compositor scrolls it as it scrolls any container") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    f.element(root, block(100));
    PrLayoutBoxStyle dialog = placedSquare(PrLayoutPosition_Fixed, 0, 0, 10);
    dialog.overflowY = PrLayoutOverflow_Scroll;
    PrLayoutNode layered = f.element(kPrLayoutNodeNone, dialog);
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    f.element(layered, block(10), &red);
    f.element(layered, block(10), &green);
    f.root = root;
    PrLayoutViewport viewport{.root = root, .extent = px(20, 20), .topLayer = &layered, .topLayerCount = 1};
    prLayoutTreeLayout(f.tree, &viewport, nullptr, 0);
    CHECK(verified(f.tree));
    PrLayoutScrollInfo info{};
    REQUIRE(prLayoutNodeScrollInfo(f.tree, layered, &info));
    CHECK(info.scrollContainer);
    CHECK(float(prLayoutScrollRangeToPx(info.range).bottom) == 10.0f);
    // What overflows it is clipped.
    CHECK(pixel(render(f.tree, 20, 20), 20, 5, 15) == "0 0 0 0");
    CHECK(prLayoutNodeScrollContainer(f.tree, prLayoutNodeFirstChild(f.tree, layered)) == layered);

    Host host;
    PrLayoutCompositorDesc desc{
        .context = &host,
        .clock = &host.clock,
        .present = hostPresent,
        .target = hostTarget,
        .wantFrame = hostWantFrame,
    };
    PrLayoutCompositor* compositor = prLayoutCompositorCreate(&desc);
    const PrLayoutScene* scene = prLayoutTreeScene(f.tree);
    CHECK(prLayoutSceneHasScroll(scene, layered));
    CHECK(prLayoutSceneScrollerAt(scene, px(5, 5), nullptr, 0) == layered);
    CHECK(prLayoutSceneScrollerAt(scene, px(15, 5), nullptr, 0) == kPrLayoutNodeNone);
    commitTree(compositor, f.tree, scene, 0, 0);
    prLayoutSceneRelease(scene);
    prLayoutCompositorFrame(compositor);
    CHECK(pixel(host.pixels, 20, 5, 5) == "255 0 0 255");
    // The wheel over the box scrolls it, and past its range the viewport, beneath which it stays.
    CHECK(prLayoutCompositorScrollAt(compositor, 0, px(5, 5), px(0, 15), PrLayoutWheelPhase_Unknown, false,
        prClockNow(&host.clock)));
    prLayoutCompositorFrame(compositor);
    CHECK(pixel(host.pixels, 20, 5, 5) == "0 255 0 255");
    prLayoutCompositorTakeScrolls(compositor, &kPresented, 1, addScroll, f.tree);
    CHECK(float(prLayoutScrollVecToPx(prLayoutNodeScroll(f.tree, layered)).y) == 10.0f);
    CHECK(float(prLayoutScrollVecToPx(prLayoutNodeScroll(f.tree, kPrLayoutNodeNone)).y) == 5.0f);
    checkRect(f.bounds(layered), 0, 0, 10, 10);
    prLayoutCompositorDestroy(compositor);
}

TEST_CASE("a box of the top layer takes its static position at the start corner of the root's initial containing block") {
    Fixture f;
    PrLayoutBoxStyle rtl = block();
    PrLayoutFontStyle font = prLayoutFontStyleDefault();
    font.direction = PrTextDirection_Rtl;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, rtl, nullptr, nullptr, &font);
    f.element(root, block(10));
    // Its own direction does not move its static position, which the root's writing mode decides.
    PrLayoutBoxStyle box = block(10);
    box.width = prLayoutLengthPx(10);
    box.position = PrLayoutPosition_Absolute;
    PrLayoutNode placed = f.element(kPrLayoutNodeNone, box);
    f.root = root;
    PrLayoutViewport viewport{.root = root, .extent = px(30, 20), .topLayer = &placed, .topLayerCount = 1};
    prLayoutTreeLayout(f.tree, &viewport, nullptr, 0);
    CHECK(verified(f.tree));
    checkRect(f.bounds(placed), 20, 0, 30, 10);
    // Percentages are of the initial containing block.
    box.width = prLayoutLengthPercent(50);
    box.height = prLayoutLengthPercent(50);
    prLayoutNodeSetStyle(f.tree, placed, f.style(box));
    prLayoutTreeLayout(f.tree, &viewport, nullptr, 0);
    CHECK(verified(f.tree));
    checkRect(f.bounds(placed), 15, 0, 30, 10);
}

TEST_CASE("a box of the top layer that is inserted or erased leaves the top layer, and the next scene shows it so") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    PrLayoutBoxStyle square = placedSquare(PrLayoutPosition_Absolute, 10, 0, 10);
    PrLayoutNode a = f.element(kPrLayoutNodeNone, square, &green);
    PrLayoutNode b = f.element(kPrLayoutNodeNone, placedSquare(PrLayoutPosition_Absolute, 0, 0, 10), &green);
    f.root = root;
    PrLayoutNode top[2] = {a, b};
    PrLayoutViewport viewport{.root = root, .extent = px(20, 20), .topLayer = top, .topLayerCount = 2};
    prLayoutTreeLayout(f.tree, &viewport, nullptr, 0);
    CHECK(verified(f.tree));
    CHECK(f.hit(PrVec2{12, 2}) == a);
    render(f.tree, 20, 20);

    // Inserted in the root, it is a box of the root, held by the root's containing block.
    PrLayoutBoxStyle inFlow = block(10);
    inFlow.width = prLayoutLengthPx(10);
    prLayoutNodeSetStyle(f.tree, a, f.style(inFlow, &green));
    prLayoutTreeInsert(f.tree, root, a, kPrLayoutNodeNone);
    viewport.topLayer = &b;
    viewport.topLayerCount = 1;
    prLayoutTreeLayout(f.tree, &viewport, nullptr, 0);
    CHECK(verified(f.tree));
    checkRect(f.bounds(a), 0, 0, 10, 10);
    CHECK(prLayoutNodeParent(f.tree, a) == root);
    CHECK(f.hit(PrVec2{2, 2}) == b);
    CHECK(pixel(render(f.tree, 20, 20), 20, 12, 2) == "0 0 0 0");
    // The paint recorded again because the top layer changed.
    CHECK(verified(f.tree));

    // Erased, it shows no more.
    prLayoutTreeErase(f.tree, b);
    viewport.topLayerCount = 0;
    prLayoutTreeLayout(f.tree, &viewport, nullptr, 0);
    CHECK(verified(f.tree));
    CHECK(f.hit(PrVec2{2, 2}) == a);
    CHECK(pixel(render(f.tree, 20, 20), 20, 2, 2) == "0 255 0 255");
    CHECK(verified(f.tree));
}

TEST_CASE("a painter draws another root in a replaced box's content, and draws again when that root changes") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle box = block(20);
    box.width = prLayoutLengthPx(40);
    PrLayoutNode node = replaced(f, root, box, prLayoutNaturalSizeNone());
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    PrLayoutNode hosted = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode fill = f.element(hosted, block(10), &green);
    // A box past the root's containing block is drawn, for the painter to clip if it clips.
    f.element(hosted, block(10), &green);
    f.root = root;
    // The painter draws the other root at its content's top left, and counts its calls.
    struct Host {
        PrLayoutTree* tree;
        PrLayoutNode root;
        uint32_t calls;
    } host{f.tree, hosted, 0};
    PrLayoutContent content{};
    content.kind = PrLayoutContentKind_Painter;
    content.painter.paint = [](void* PR_NULLABLE context, PrVec2, PrDrawRecorder* recorder) {
        Host* h = static_cast<Host*>(context);
        ++h->calls;
        prLayoutNodeDraw(h->tree, h->root, recorder);
    };
    content.painter.context = &host;
    prLayoutNodeSetContent(f.tree, node, &content);
    PrLayoutViewport viewport{.root = root, .extent = px(40, 40)};
    PrLayoutRoot others[1] = {{.node = hosted, .extent = px(20, 10)}};
    prLayoutTreeLayout(f.tree, &viewport, others, 1);
    CHECK(prLayoutNodeDrawingRevision(f.tree, hosted) == 0);
    Array<uint8_t> pixels = render(f.tree, 40, 40);
    CHECK(host.calls == 1);
    uint64_t first = prLayoutNodeDrawingRevision(f.tree, hosted);
    CHECK(first != 0);
    CHECK(prLayoutNodeDrawingRevision(f.tree, root) == 0);
    CHECK(pixel(pixels, 40, 5, 5) == "0 255 0 255");
    CHECK(pixel(pixels, 40, 25, 5) == "0 0 0 0");
    CHECK(pixel(pixels, 40, 5, 15) == "0 255 0 255");

    // Painting again draws nothing again. A change in the other root draws the box again.
    render(f.tree, 40, 40);
    CHECK(host.calls == 1);
    CHECK(prLayoutNodeDrawingRevision(f.tree, hosted) == first);
    prLayoutNodeSetStyle(f.tree, fill, f.style(block(10), &red));
    prLayoutTreeLayout(f.tree, &viewport, others, 1);
    pixels = render(f.tree, 40, 40);
    CHECK(host.calls == 2);
    CHECK(prLayoutNodeDrawingRevision(f.tree, hosted) != first);
    CHECK(pixel(pixels, 40, 5, 5) == "255 0 0 255");
    render(f.tree, 40, 40);
    CHECK(host.calls == 2);
    CHECK(verified(f.tree));
}

TEST_CASE("every root that a frame creates is committed, and a root that it does not create again is erased") {
    Fixture f;
    uint32_t box = f.style(block(10));
    prLayoutTreeBeginFrame(f.tree);
    PrLayoutNode first = prLayoutTreeFrameElement(f.tree, kPrLayoutNodeNone, 0, box);
    PrLayoutNode second = prLayoutTreeFrameElement(f.tree, kPrLayoutNodeNone, 0, box);
    PrLayoutNode roots[2] = {};
    CHECK(prLayoutTreeFrameRoots(f.tree, roots, 2) == 2);
    CHECK(roots[0] == first);
    CHECK(roots[1] == second);
    PrLayoutViewport viewport{.root = first, .extent = px(40, 40)};
    PrLayoutRoot others[1] = {{.node = second, .extent = px(20, 10)}};
    prLayoutTreeLayout(f.tree, &viewport, others, 1);
    CHECK(prLayoutTreeFrameRoots(f.tree, nullptr, 0) == 2);
    CHECK(verified(f.tree));

    prLayoutTreeBeginFrame(f.tree);
    PrLayoutNode again = prLayoutTreeFrameElement(f.tree, kPrLayoutNodeNone, 0, box);
    CHECK(again == first);
    prLayoutTreeLayout(f.tree, &viewport, nullptr, 0);
    CHECK_FALSE(prLayoutNodeIsValid(f.tree, second));
    CHECK(prLayoutTreeFrameRoots(f.tree, nullptr, 0) == 1);
    CHECK(verified(f.tree));
}

TEST_CASE("text in an aliased font covers each pixel of a glyph whole or not at all") {
    const bool aliaseds[] = {false, true};
    for (bool aliased : aliaseds) {
        CAPTURE(aliased);
        Fixture f(aliased);
        PrLayoutFontStyle font = prLayoutFontStyleDefault();
        font.font = textFontOf(20);
        PrLayoutNode root = f.element(kPrLayoutNodeNone, block(), nullptr, nullptr, &font);
        f.text(root, "sow");
        f.layout(px(60, 30));
        Array<uint8_t> pixels = render(f.tree, 60, 30);
        uint32_t covered = 0;
        uint32_t partial = 0;
        for (uint32_t i = 3; i < pixels.count(); i += 4) {
            covered += pixels[i] == 255;
            partial += pixels[i] != 0 && pixels[i] != 255;
        }
        CHECK(covered > 0);
        CHECK((partial == 0) == aliased);
    }
}

TEST_CASE("a scroll container clips and scrolls its content") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle scroller = block(20);
    scroller.overflowY = PrLayoutOverflow_Scroll;
    PrLayoutNode s = f.element(root, scroller);
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    f.element(s, block(20));
    f.element(s, block(20), &green);
    f.layout(px(20, 40));
    Array<uint8_t> before = render(f.tree, 20, 40);
    CHECK(pixel(before, 20, 10, 10) == "0 0 0 0");
    CHECK(pixel(before, 20, 10, 30) == "0 0 0 0");
    prLayoutNodeSetScroll(f.tree, s, scrollPx(0, 100));
    Array<uint8_t> after = render(f.tree, 20, 40);
    CHECK(pixel(after, 20, 10, 10) == "0 255 0 255");
    CHECK(pixel(after, 20, 10, 30) == "0 0 0 0");
}

TEST_CASE("a scene scrolls a container's content as it plays, and a scroll records nothing") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle scroller = block(20);
    scroller.overflowY = PrLayoutOverflow_Scroll;
    PrLayoutNode s = f.element(root, scroller);
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    f.element(s, block(20), &red);
    f.element(s, block(20), &green);
    // A positioned box in the container scrolls with it, as a layer of its own.
    PrLayoutBoxStyle lifted = block(10);
    lifted.position = PrLayoutPosition_Relative;
    f.element(s, lifted, &red);
    f.layout(px(20, 40));
    Array<uint8_t> before = render(f.tree, 20, 40);
    CHECK(pixel(before, 20, 10, 10) == "255 0 0 255");

    PrLayoutScrollInfo info{};
    REQUIRE(prLayoutNodeScrollInfo(f.tree, s, &info));
    CHECK(info.scrollContainer);
    CHECK(prLayoutScrollRangeToPx(info.range).bottom == 30.0f);
    CHECK(info.userAxes == PrLayoutScrollFlag_Y);

    // The offset is clamped to the range, and the scene, which holds no offset, is the same one.
    const PrLayoutScene* last = prLayoutTreeScene(f.tree);
    prLayoutNodeSetScroll(f.tree, s, scrollPx(0, 100));
    const PrLayoutScene* scrolled = prLayoutTreeScene(f.tree);
    CHECK(scrolled == last);
    prLayoutSceneRelease(scrolled);
    prLayoutSceneRelease(last);
    Array<uint8_t> after = render(f.tree, 20, 40);
    CHECK(prLayoutTreeStats(f.tree).layersRecorded == 0);
    CHECK(pixel(after, 20, 10, 2) == "0 255 0 255");
    CHECK(pixel(after, 20, 10, 15) == "255 0 0 255");
    CHECK(pixel(after, 20, 10, 30) == "0 0 0 0");
    CHECK(verified(f.tree));
    REQUIRE(prLayoutNodeScrollInfo(f.tree, s, &info));
    CHECK(prLayoutScrollVecToPxFloat(info.offset).y == 30.0f);

    // A scene holds no offsets: a player plays it at the player's offsets, and the tree's offsets are the tree's own.
    const PrLayoutScene* scene = prLayoutTreeScene(f.tree);
    CHECK(prLayoutSceneHasScroll(scene, s));
    Array<PrLayoutSceneScroll> scrolls = treeScrolls(f.tree, scene);
    REQUIRE(scrolls.count() == 2);
    CHECK(scrolls[0].node == kPrLayoutNodeNone);
    CHECK(scrolls[1].node == s);
    CHECK(scrolls[1].offset == scrollPx(0, 30));
    PrLayoutSceneScroll offset{s, PrLayoutScrollVec{}};
    PrLayoutPlayer* player = prLayoutPlayerCreate();
    PrLayoutScenePlayOptions options = prLayoutScenePlayOptionsDefault();
    options.scrolls = &offset;
    options.scrollCount = 1;
    PrDrawPlay play = prLayoutScenePlay(scene, player, &options);
    Array<uint8_t> played(20 * 40 * 4);
    PrPixels into{played.data(), size_t(20) * 4, {20, 40}};
    REQUIRE(harnessRenderPlay(play, into) == PrStatus_Ok);
    prLayoutPlayerDestroy(player);
    prLayoutSceneRelease(scene);
    CHECK(pixel(played, 20, 10, 10) == "255 0 0 255");
}

TEST_CASE("the viewport scrolls the document, as the root's overflow lets it") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    f.element(root, block(50));
    PrLayoutNode last = f.element(root, block(50), &green);
    f.layout(px(20, 40));
    PrLayoutScrollInfo info{};
    REQUIRE(prLayoutNodeScrollInfo(f.tree, kPrLayoutNodeNone, &info));
    CHECK(prLayoutScrollRangeToPx(info.range).bottom == 60.0f);
    CHECK(info.userAxes == (PrLayoutScrollFlag_X | PrLayoutScrollFlag_Y));
    // The root itself is no scroll container: its overflow is the viewport's.
    REQUIRE(prLayoutNodeScrollInfo(f.tree, root, &info));
    CHECK_FALSE(info.scrollContainer);

    render(f.tree, 20, 40);
    prLayoutNodeSetScroll(f.tree, kPrLayoutNodeNone, scrollPx(0, 60));
    Array<uint8_t> pixels = render(f.tree, 20, 40);
    CHECK(pixel(pixels, 10, 10, 10) == "0 255 0 255");
    CHECK(prLayoutTreeStats(f.tree).layersRecorded == 0);
    // Geometry as painted is scrolled; as laid out it is not.
    CHECK(prLayoutRectToPx(prLayoutNodeBounds(f.tree, last, PrLayoutCoordinates_Viewport)).top == -10.0f);
    CHECK(prLayoutRectToPx(prLayoutNodeBounds(f.tree, last, PrLayoutCoordinates_Layout)).top == 50.0f);
    CHECK(f.hit(PrVec2{10, 10}) == last);

    // A root that clips lets script scroll the viewport, but not a user.
    PrLayoutBoxStyle hidden = block();
    hidden.overflowY = PrLayoutOverflow_Hidden;
    prLayoutNodeSetStyle(f.tree, root, f.style(hidden));
    f.layout(px(20, 40));
    REQUIRE(prLayoutNodeScrollInfo(f.tree, kPrLayoutNodeNone, &info));
    CHECK(info.userAxes == PrLayoutScrollFlag_X);
    CHECK(prLayoutScrollVecToPxFloat(info.offset).y == 60.0f);
}

TEST_CASE("geometry follows the boxes as they move, whether a query looks for one node or reads every box placed") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    Array<PrLayoutNode> blocks;
    for (int i = 0; i < 40; ++i)
        blocks.push(f.element(root, block(10)));
    PrLayoutNode last = blocks.last();
    // The first queries look up one node's boxes each, and the rest read every placed box once, when that costs less.
    auto checkAll = [&](double first) {
        const PrLayoutCoordinates spaces[] = {PrLayoutCoordinates_Viewport, PrLayoutCoordinates_Layout};
        for (PrLayoutCoordinates coordinates : spaces) {
            for (uint32_t i = 0; i < blocks.count(); ++i) {
                double top = i == 0 ? 0 : first + 10 * double(i - 1);
                double bottom = i == 0 ? first : top + 10;
                checkRect(prLayoutRectToPx(prLayoutNodeBounds(f.tree, blocks[i], coordinates)), 0, top, 100, bottom);
            }
        }
    };
    f.layout(px(100, 100));
    checkAll(10);
    CHECK(verified(f.tree));

    // A layout that moves boxes moves what queries answer, and one that moves none keeps it.
    prLayoutNodeSetStyle(f.tree, blocks[0], f.style(block(30)));
    f.layout(px(100, 100));
    checkAll(30);
    f.layout(px(100, 100));
    checkAll(30);
    CHECK(verified(f.tree));

    // A paint changes no box, and a transform moves one in the viewport without a layout.
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    prLayoutNodeSetStyle(f.tree, last, f.style(block(10), &red));
    checkAll(30);
    PrLayoutEffectStyle moved = prLayoutEffectStyleDefault();
    moved.transform = prLayoutTransformFromAffine2(prAffine2Translate(PrVec2{5, 0}));
    prLayoutNodeSetStyle(f.tree, last, f.style(block(10), &red, &moved));
    checkRect(f.bounds(last), 5, 410, 105, 420);
    checkRect(prLayoutRectToPx(prLayoutNodeBounds(f.tree, last, PrLayoutCoordinates_Layout)), 0, 410, 100, 420);
    CHECK(verified(f.tree));
    for (PrLayoutNode node : blocks)
        f.bounds(node);

    // A scroll moves boxes in the viewport, and not as laid out.
    prLayoutNodeSetScroll(f.tree, kPrLayoutNodeNone, scrollPx(0, 50));
    checkRect(f.bounds(last), 5, 360, 105, 370);
    checkRect(prLayoutRectToPx(prLayoutNodeBounds(f.tree, last, PrLayoutCoordinates_Layout)), 0, 410, 100, 420);
    CHECK(verified(f.tree));
}

TEST_CASE("geometry as laid out is before transforms, and hit testing lists every node at a point") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle box = block(20);
    box.width = prLayoutLengthPx(20);
    PrLayoutEffectStyle effects = prLayoutEffectStyleDefault();
    effects.transform = prLayoutTransformFromAffine2(prAffine2Translate(PrVec2{5, 0}));
    PrLayoutNode moved = f.element(root, box, nullptr, &effects);
    PrLayoutNode inner = f.element(moved, block(10));
    f.layout(px(100, 100));
    checkRect(prLayoutRectToPx(prLayoutNodeBounds(f.tree, moved, PrLayoutCoordinates_Viewport)), 5, 0, 25, 20);
    checkRect(prLayoutRectToPx(prLayoutNodeBounds(f.tree, moved, PrLayoutCoordinates_Layout)), 0, 0, 20, 20);
    PrLayoutNode hits[4] = {};
    REQUIRE(prLayoutTreeHitTest(f.tree, px(10, 5), hits, 4) == 3);
    CHECK(hits[0] == inner);
    CHECK(hits[1] == moved);
    CHECK(hits[2] == root);
    CHECK(prLayoutTreeHitTest(f.tree, px(2, 5), nullptr, 0) == 1);
}

TEST_CASE("a box whose pointer events are none is not hit, nor is its text, and a box inside it that takes them is") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutColorStyle none = prLayoutColorStyleDefault();
    none.pointerEvents = PrLayoutPointerEvents_None;
    PrLayoutBoxStyle box = block(40);
    PrLayoutStyle record = prLayoutStyleDefault();
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
    record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(f.tree, &none);
    PrLayoutNode outer = prLayoutNodeCreateElement(f.tree, root, prLayoutStyleIntern(f.tree, &record));
    PrLayoutNode inner = f.element(outer, block(10));
    PrLayoutNode words = f.text(outer, "words");
    f.layout(px(100, 100));
    PrRect text = f.bounds(words);
    REQUIRE(text.top >= 10);
    CHECK(f.hit(PrVec2{5, 5}) == inner);
    CHECK(f.hit(PrVec2{text.left + 1, text.top + 1}) == root);
    CHECK(f.hit(PrVec2{90, 35}) == root);
}

TEST_CASE("a user's scroll passes a scroll container that takes no pointer, except over a box in it that takes one") {
    // A scroll container whose pointer events are none holds a box that takes them, above one that does not.
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutColorStyle none = prLayoutColorStyleDefault();
    none.pointerEvents = PrLayoutPointerEvents_None;
    PrLayoutStyle record = prLayoutStyleDefault();
    PrLayoutBoxStyle scroller = block(40);
    scroller.overflowY = PrLayoutOverflow_Auto;
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &scroller);
    record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(f.tree, &none);
    PrLayoutNode container = prLayoutNodeCreateElement(f.tree, root, prLayoutStyleIntern(f.tree, &record));
    f.element(container, block(10));
    PrLayoutBoxStyle tall = block(100);
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &tall);
    prLayoutNodeCreateElement(f.tree, container, prLayoutStyleIntern(f.tree, &record));
    f.element(root, block(1000));
    f.layout(px(100, 100));
    const PrLayoutScene* scene = prLayoutTreeScene(f.tree);
    CHECK(prLayoutSceneScrollerAt(scene, px(5, 5), nullptr, 0) == container);
    CHECK(prLayoutSceneScrollerAt(scene, px(5, 30), nullptr, 0) == kPrLayoutNodeNone);
    prLayoutSceneRelease(scene);
}

TEST_CASE("a box that takes the pointer is recorded again when the scroll container it is in starts taking it") {
    // A positioned box, whose recording is cached apart from the container's, or which has a layer of its own, takes
    // the pointer in a scroll container that does not. A user's scroll over the box starts in the container until the
    // container takes the pointer itself, which changes nothing of the box.
    bool layer = false;
    SUBCASE("in a part") {}
    SUBCASE("in a layer") {
        layer = true;
    }
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutColorStyle none = prLayoutColorStyleDefault();
    none.pointerEvents = PrLayoutPointerEvents_None;
    PrLayoutColorStyle takes = prLayoutColorStyleDefault();
    PrLayoutBoxStyle scroller = block(40);
    scroller.overflowY = PrLayoutOverflow_Auto;
    scroller.position = PrLayoutPosition_Relative;
    auto record = [&](const PrLayoutBoxStyle& box, const PrLayoutColorStyle& color) {
        PrLayoutStyle style = prLayoutStyleDefault();
        style.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
        style.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(f.tree, &color);
        return prLayoutStyleIntern(f.tree, &style);
    };
    PrLayoutNode container = prLayoutNodeCreateElement(f.tree, root, record(scroller, none));
    PrLayoutBoxStyle placed = block(10);
    placed.position = PrLayoutPosition_Absolute;
    placed.width = prLayoutLengthPx(10);
    PrLayoutStyle box = prLayoutStyleRecord(f.tree, record(placed, takes));
    PrLayoutEffectStyle layered = prLayoutEffectStyleDefault();
    layered.layer = layer;
    box.groups[PrLayoutGroup_Effect] = prLayoutEffectStyleIntern(f.tree, &layered);
    prLayoutNodeCreateElement(f.tree, container, prLayoutStyleIntern(f.tree, &box));
    prLayoutNodeCreateElement(f.tree, container, record(block(100), none));
    f.element(root, block(1000));
    f.layout(px(100, 100));
    const PrLayoutScene* scene = prLayoutTreeScene(f.tree);
    CHECK(prLayoutSceneScrollerAt(scene, px(5, 5), nullptr, 0) == container);
    CHECK(prLayoutSceneScrollerAt(scene, px(50, 30), nullptr, 0) == kPrLayoutNodeNone);
    prLayoutSceneRelease(scene);
    CHECK(verified(f.tree));
    prLayoutNodeSetStyle(f.tree, container, record(scroller, takes));
    f.layout(px(100, 100));
    scene = prLayoutTreeScene(f.tree);
    CHECK(prLayoutSceneScrollerAt(scene, px(50, 30), nullptr, 0) == container);
    prLayoutSceneRelease(scene);
    CHECK(verified(f.tree));
    prLayoutNodeSetStyle(f.tree, container, record(scroller, none));
    f.layout(px(100, 100));
    scene = prLayoutTreeScene(f.tree);
    CHECK(prLayoutSceneScrollerAt(scene, px(5, 5), nullptr, 0) == container);
    CHECK(prLayoutSceneScrollerAt(scene, px(50, 30), nullptr, 0) == kPrLayoutNodeNone);
    prLayoutSceneRelease(scene);
    CHECK(verified(f.tree));
}

TEST_CASE("a box with inline-size containment shrink-wraps to its contained size or characters, not its content") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    auto contained = [&](float intrinsic, uint16_t characters, float width) {
        PrLayoutBoxStyle box = prLayoutBoxStyleDefault();
        box.display = PrLayoutDisplay_InlineBlock;
        box.containInline = 1;
        box.containIntrinsicWidth = intrinsic >= 0 ? prLayoutLengthPx(intrinsic) : prLayoutLengthNone();
        box.intrinsicCharacters = characters;
        if (width >= 0)
            box.width = prLayoutLengthPx(width);
        PrLayoutNode node = f.element(root, box);
        f.text(node, "a long run of content that the containment ignores");
        return node;
    };
    PrLayoutNode sized = contained(30, 0, -1);
    PrLayoutNode none = contained(-1, 0, -1);
    PrLayoutNode one = contained(-1, 1, -1);
    PrLayoutNode twenty = contained(-1, 20, -1);
    PrLayoutNode authored = contained(30, 20, 70);
    f.layout(px(2000, 400));
    auto width = [&](PrLayoutNode node) { return f.bounds(node).right - f.bounds(node).left; };
    CHECK(width(sized) == doctest::Approx(30));
    CHECK(width(none) == doctest::Approx(0));
    // n characters are n - 1 average advances and one maximum advance.
    CHECK(width(one) > 0);
    PrTextFont* font = textFontOf(prFontStyleDefault().size);
    PrFontMetrics metrics = prFontMetrics(prTextFontMatchedFont(font, prTextFontFirst(font)));
    float size = prTextFontStyle(font).size;
    CHECK(width(twenty) - width(one) == doctest::Approx(19 * metrics.averageAdvance * size).epsilon(0.01));
    CHECK(width(authored) == doctest::Approx(70));
}

TEST_CASE("a box with size containment takes its contained block size, which its limits clamp, not its content's") {
    // Each box has 5px of padding above and below, and three lines of content that the containment ignores.
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    auto contained = [&](float intrinsic, float minimum) {
        PrLayoutBoxStyle box = block();
        box.containInline = 1;
        box.containBlock = 1;
        box.containIntrinsicHeight = intrinsic >= 0 ? prLayoutLengthPx(intrinsic) : prLayoutLengthNone();
        if (minimum >= 0)
            box.minHeight = prLayoutLengthPx(minimum);
        box.padding[PrRectSide_Top] = prLayoutLengthPx(5);
        box.padding[PrRectSide_Bottom] = prLayoutLengthPx(5);
        PrLayoutNode node = f.element(root, box);
        f.text(node, "one");
        f.element(node, block(0));
        f.text(node, "two");
        f.element(node, block(0));
        f.text(node, "three");
        return node;
    };
    PrLayoutNode none = contained(-1, -1);
    PrLayoutNode sized = contained(30, -1);
    PrLayoutNode limited = contained(30, 50);
    f.layout(px(400, 400));
    CHECK(verified(f.tree));
    CHECK(prRectHeight(f.bounds(none)) == 10);
    CHECK(prRectHeight(f.bounds(sized)) == 40);
    CHECK(prRectHeight(f.bounds(limited)) == 60);
}

TEST_CASE("margins collapse through the block-end edge of a box with size containment, whose block size is automatic") {
    // A box contained to 40px holds a 10px block with a 20px bottom margin, which collapses through the box's bottom
    // edge, as through a box that a minimum enlarges. An empty contained box collapses through between two blocks.
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle containing = block();
    containing.containInline = 1;
    containing.containBlock = 1;
    containing.containIntrinsicHeight = prLayoutLengthPx(40);
    PrLayoutNode box = f.element(root, containing);
    PrLayoutBoxStyle child = block(10);
    child.margin[PrRectSide_Bottom] = prLayoutLengthPx(20);
    f.element(box, child);
    PrLayoutBoxStyle spaced = block(10);
    spaced.margin[PrRectSide_Bottom] = prLayoutLengthPx(30);
    PrLayoutNode before = f.element(root, spaced);
    PrLayoutBoxStyle empty = block();
    empty.containInline = 1;
    empty.containBlock = 1;
    empty.margin[PrRectSide_Top] = prLayoutLengthPx(20);
    empty.margin[PrRectSide_Bottom] = prLayoutLengthPx(20);
    f.element(root, empty);
    PrLayoutBoxStyle after = block(10);
    after.margin[PrRectSide_Top] = prLayoutLengthPx(10);
    PrLayoutNode last = f.element(root, after);
    f.layout(px(400, 400));
    CHECK(verified(f.tree));
    CHECK(prRectHeight(f.bounds(box)) == 40);
    CHECK(f.bounds(before).top == 60);
    CHECK(f.bounds(last).top == 100);
}

TEST_CASE("a box with size containment in an orthogonal flow contributes its contained size to its container") {
    // A vertical-lr float in a horizontal container shrink-wraps to the width that its block axis has.
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutFontStyle vertical = prLayoutFontStyleDefault();
    vertical.writingMode = PrLayoutWritingMode_VerticalLr;
    PrLayoutBoxStyle box = block();
    box.floating = PrLayoutFloat_Left;
    box.height = prLayoutLengthPx(100);
    box.containInline = 1;
    box.containBlock = 1;
    box.containIntrinsicWidth = prLayoutLengthPx(25);
    PrLayoutNode floated = f.element(root, box, nullptr, nullptr, &vertical);
    f.text(floated, "a long run of content that the containment ignores");
    f.layout(px(400, 400));
    CHECK(verified(f.tree));
    CHECK(prRectWidth(f.bounds(floated)) == 25);
}

TEST_CASE("a replaced box with size containment has its contained natural size and no natural ratio") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    auto image = [&](float width, float intrinsicWidth, float intrinsicHeight) {
        PrLayoutBoxStyle box = prLayoutBoxStyleDefault();
        box.display = PrLayoutDisplay_Block;
        box.containInline = 1;
        box.containBlock = 1;
        if (width >= 0)
            box.width = prLayoutLengthPx(width);
        if (intrinsicWidth >= 0)
            box.containIntrinsicWidth = prLayoutLengthPx(intrinsicWidth);
        if (intrinsicHeight >= 0)
            box.containIntrinsicHeight = prLayoutLengthPx(intrinsicHeight);
        return replaced(f, root, box, natural(100, 50));
    };
    PrLayoutNode empty = image(-1, -1, -1);
    PrLayoutNode sized = image(-1, 40, 20);
    PrLayoutNode wide = image(60, -1, -1);
    f.layout(px(400, 400));
    CHECK(verified(f.tree));
    CHECK(prRectWidth(f.bounds(empty)) == 0);
    CHECK(prRectHeight(f.bounds(empty)) == 0);
    CHECK(prRectWidth(f.bounds(sized)) == 40);
    CHECK(prRectHeight(f.bounds(sized)) == 20);
    CHECK(prRectWidth(f.bounds(wide)) == 60);
    CHECK(prRectHeight(f.bounds(wide)) == 0);
}

TEST_CASE("the block size that size containment gives a box is still automatic for the percentages of its content") {
    // A box contained to 200px holds a block 50% tall, which is as tall as its content, as in an automatic block size.
    // Another, contained to 30px, has a minimum of max-content, which is its contained size, and a third, 100px wide
    // with an aspect ratio of 2, grows from 50px to its contained 80px.
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    auto contained = [&](float intrinsic) {
        PrLayoutBoxStyle box = block();
        box.containInline = 1;
        box.containBlock = 1;
        box.containIntrinsicHeight = prLayoutLengthPx(intrinsic);
        return box;
    };
    PrLayoutNode outer = f.element(root, contained(200));
    PrLayoutBoxStyle half = block();
    half.height = prLayoutLengthPercent(50);
    PrLayoutNode inner = f.element(outer, half);
    PrLayoutBoxStyle keyword = contained(30);
    keyword.minHeight = prLayoutLengthMaxContent();
    PrLayoutNode limited = f.element(root, keyword);
    f.text(limited, "one");
    f.element(limited, block(0));
    f.text(limited, "two");
    f.element(limited, block(0));
    f.text(limited, "three");
    PrLayoutBoxStyle ratio = contained(80);
    ratio.width = prLayoutLengthPx(100);
    ratio.aspectRatio = 2;
    PrLayoutNode grown = f.element(root, ratio);
    f.layout(px(400, 600));
    CHECK(verified(f.tree));
    CHECK(prRectHeight(f.bounds(outer)) == 200);
    CHECK(prRectHeight(f.bounds(inner)) == 0);
    CHECK(prRectHeight(f.bounds(limited)) == 30);
    CHECK(prRectHeight(f.bounds(grown)) == 80);
}

TEST_CASE("a replaced box with inline-size containment has its contained natural width, its own height and no ratio") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle box = prLayoutBoxStyleDefault();
    box.display = PrLayoutDisplay_Block;
    box.containInline = 1;
    PrLayoutNode image = replaced(f, root, box, natural(60, 60));
    f.layout(px(400, 400));
    CHECK(verified(f.tree));
    CHECK(prRectWidth(f.bounds(image)) == 0);
    CHECK(prRectHeight(f.bounds(image)) == 60);
}

TEST_CASE("text runs on either side of an inline box meet it") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode before = f.text(root, "with ");
    PrLayoutNode span = f.element(root, inlineBox());
    PrLayoutNode inside = f.text(span, "bold");
    PrLayoutNode after = f.text(root, ", and");
    f.layout(px(300, 100));
    PrRect a = f.bounds(before);
    PrRect s = f.bounds(span);
    PrRect i = f.bounds(inside);
    PrRect b = f.bounds(after);
    CHECK(double(s.left) == doctest::Approx(double(a.right)));
    CHECK(double(i.right) == doctest::Approx(double(s.right)));
    CHECK(double(b.left) == doctest::Approx(double(s.right)));
}

TEST_CASE("a layout keeps the results of what has not changed") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode a = f.element(root, block(10));
    PrLayoutNode b = f.element(root, block());
    PrLayoutNode text = f.text(b, "some words");
    PrLayoutNode c = f.element(root, block(30));
    f.layout(px(200, 100));
    CHECK(prLayoutTreeStats(f.tree).blocksLaidOut == 4);
    CHECK(verified(f.tree));

    // Nothing changed: the root is clean, so the layout reaches no box and the last result stands.
    f.layout(px(200, 100));
    CHECK(prLayoutTreeStats(f.tree).blocksLaidOut == 0);
    CHECK(prLayoutTreeStats(f.tree).blocksReused == 0);
    CHECK(verified(f.tree));

    // A leaf's size: the leaf and the root are laid out again, and its siblings are kept.
    prLayoutNodeSetStyle(f.tree, a, f.style(block(20)));
    f.layout(px(200, 100));
    CHECK(prLayoutTreeStats(f.tree).blocksLaidOut == 2);
    CHECK(prLayoutTreeStats(f.tree).blocksReused == 2);
    CHECK(f.bounds(c).top == 20.0f + f.bounds(b).bottom - f.bounds(b).top);
    CHECK(verified(f.tree));

    // A background alone changes no layout.
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    prLayoutNodeSetStyle(f.tree, c, f.style(block(30), &red));
    f.layout(px(200, 100));
    CHECK(prLayoutTreeStats(f.tree).blocksLaidOut == 0);

    // Text lays out its block container again, and the lines with it.
    prLayoutNodeSetText(f.tree, text, "other words");
    f.layout(px(200, 100));
    CHECK(prLayoutTreeStats(f.tree).blocksLaidOut == 2);
    CHECK(prLayoutTreeStats(f.tree).linesLaidOut == 1);
    CHECK(verified(f.tree));

    // A new child lays out its parent, and a new width lays out every box whose space it changes.
    PrLayoutNode d = f.element(root, block(5));
    f.layout(px(200, 100));
    CHECK(prLayoutTreeStats(f.tree).blocksLaidOut == 2);
    CHECK(f.bounds(d).bottom == f.bounds(root).bottom);
    f.layout(px(150, 100));
    CHECK(prLayoutTreeStats(f.tree).blocksLaidOut == 5);
    CHECK(verified(f.tree));
}

TEST_CASE("a box keeps its result through its container's resize where it resolves to the same inline size") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    // A box of fixed width, and one whose auto width its max-width caps, each centred by auto margins.
    PrLayoutBoxStyle fixed = block();
    fixed.width = prLayoutLengthPx(50);
    PrLayoutNode a = f.element(root, fixed);
    f.text(a, "words");
    PrLayoutBoxStyle capped = block();
    capped.maxWidth = prLayoutLengthPx(60);
    capped.margin[PrRectSide_Left] = prLayoutLengthAuto();
    capped.margin[PrRectSide_Right] = prLayoutLengthAuto();
    PrLayoutNode b = f.element(root, capped);
    f.text(b, "words");
    // A box whose margins leave it no width at either size.
    PrLayoutBoxStyle squeezed = block(10);
    squeezed.margin[PrRectSide_Left] = prLayoutLengthPx(150);
    squeezed.margin[PrRectSide_Right] = prLayoutLengthPx(150);
    PrLayoutNode c = f.element(root, squeezed);
    f.element(c, block(5));
    // A box whose padding is a percentage of its containing block's width, and one of auto width.
    PrLayoutBoxStyle padded = block(10);
    padded.width = prLayoutLengthPx(50);
    padded.padding[PrRectSide_Left] = prLayoutLengthPercent(10);
    PrLayoutNode d = f.element(root, padded);
    PrLayoutNode e = f.element(root, block(10));
    f.layout(px(200, 100));
    CHECK(verified(f.tree));

    // The root and the boxes whose width follows it are laid out again; the others are kept.
    f.layout(px(250, 100));
    CHECK(prLayoutTreeStats(f.tree).blocksLaidOut == 3);
    CHECK(prLayoutTreeStats(f.tree).blocksReused == 3);
    CHECK(f.bounds(a).right - f.bounds(a).left == 50.0f);
    CHECK(f.bounds(b).left == 95.0f);
    CHECK(f.bounds(c).right - f.bounds(c).left == 0.0f);
    CHECK(f.bounds(d).right - f.bounds(d).left == 75.0f);
    CHECK(f.bounds(e).right - f.bounds(e).left == 250.0f);
    CHECK(verified(f.tree));

    // Back again, from the results kept at the new size.
    f.layout(px(200, 100));
    CHECK(prLayoutTreeStats(f.tree).blocksReused == 3);
    CHECK(f.bounds(b).left == 70.0f);
    CHECK(verified(f.tree));
}

TEST_CASE("verifying a tree publishes nothing: its placements, queries and recordings stand, whatever it finds") {
    Fixture f;
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block(), &red);
    PrLayoutBoxStyle relative = block(30);
    relative.position = PrLayoutPosition_Relative;
    relative.padding[PrRectSide_Left] = prLayoutLengthPercent(10);
    PrLayoutNode holder = f.element(root, relative, &red);
    PrLayoutBoxStyle absolute = block(10);
    absolute.position = PrLayoutPosition_Absolute;
    absolute.width = prLayoutLengthPx(10);
    f.element(holder, absolute, &red);
    PrLayoutBoxStyle fixed = absolute;
    fixed.position = PrLayoutPosition_Fixed;
    f.element(root, fixed, &red);
    PrLayoutNode paragraph = f.element(root, block());
    f.text(paragraph, "some words ");
    PrLayoutBoxStyle atomic = block(10);
    atomic.display = PrLayoutDisplay_InlineBlock;
    atomic.width = prLayoutLengthPx(20);
    f.element(paragraph, atomic, &red);
    f.layout(px(100, 100));
    render(f.tree, 100, 100);

    // Each node's placement, the fragment it holds, and what queries answer of it.
    struct Published {
        LayoutPlacement placement;
        PrLayoutRect bounds;
        PrLayoutVec content;
    };
    LayoutTree* t = f.tree;
    auto published = [&] {
        Array<Published> out;
        for (LayoutNodeIndex node = 0; node < t->nodes.count; ++node) {
            if (!t->nodes.data[node].live)
                continue;
            PrLayoutNode name = layoutNodeName(t, node);
            out.push(Published{
                layoutCachePlacement(t->cache, node),
                prLayoutNodeBounds(f.tree, name, PrLayoutCoordinates_Viewport),
                prLayoutNodeContentExtent(f.tree, name),
            });
        }
        return out;
    };
    auto same = [](const Array<Published>& a, const Array<Published>& b) {
        bool equal = a.count() == b.count();
        for (uint32_t i = 0; i < a.count() && equal; ++i) {
            const LayoutPlacement& x = a[i].placement;
            const LayoutPlacement& y = b[i].placement;
            equal = x.parent == y.parent && x.offset == y.offset && x.fragment == y.fragment &&
                prMemEquals(&a[i].bounds, &b[i].bounds, sizeof(PrLayoutRect)) && a[i].content == b[i].content;
        }
        return equal;
    };
    Array<Published> before = published();
    CHECK(verified(f.tree));
    CHECK(same(before, published()));
    render(f.tree, 100, 100);
    CHECK(prLayoutTreeStats(f.tree).layersRecorded == 0);

    // A placement made wrong fails verification, which leaves the placement as it found it.
    LayoutPlacement& placement = t->cache.placements.data[layoutNodeIndex(t, holder)];
    placement.offset.x = placement.offset.x + PrLayoutUnit{1};
    before = published();
    CHECK(!prLayoutTreeVerify(f.tree, nullptr));
    CHECK(same(before, published()));
}

TEST_CASE("an inline context keeps its shaped text while only its width or what it paints changes") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode paragraph = f.element(root, block());
    PrLayoutNode words = f.text(paragraph, "some words that break across lines ");
    PrLayoutBoxStyle padded = inlineBox();
    padded.padding[PrRectSide_Left] = prLayoutLengthPercent(10);
    PrLayoutNode span = f.element(paragraph, padded);
    f.text(span, "and a span");
    f.layout(px(200, 100));
    CHECK(prLayoutTreeStats(f.tree).inlinesShaped == 1);

    // A new width breaks the lines again and resolves the box's percentage, from the shaped text kept.
    f.layout(px(90, 100));
    CHECK(prLayoutTreeStats(f.tree).inlinesShaped == 0);
    CHECK(prLayoutTreeStats(f.tree).linesLaidOut > 1);
    CHECK(verified(f.tree));

    // A color is no change to the text. New text, or a removed node, shapes it again.
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    prLayoutNodeSetStyle(f.tree, span, f.style(padded, &green));
    f.layout(px(100, 100));
    CHECK(prLayoutTreeStats(f.tree).inlinesShaped == 0);
    CHECK(verified(f.tree));
    prLayoutNodeSetText(f.tree, words, "other words ");
    f.layout(px(100, 100));
    CHECK(prLayoutTreeStats(f.tree).inlinesShaped == 1);
    prLayoutTreeErase(f.tree, span);
    f.layout(px(100, 100));
    CHECK(prLayoutTreeStats(f.tree).inlinesShaped == 1);
    CHECK(verified(f.tree));
}

TEST_CASE("a box laid out as an inline box between layouts as an inline-block keeps no result from before") {
    // A span in a writing mode other than its container's is laid out as an inline-block, which keeps its result. A
    // change of the container's writing mode lays it out as an inline box, whose context takes the change inside it, a
    // new box out of flow. Another lays it out as an inline-block again, from that change and not from the result it
    // kept, so that the box out of flow is in the fragment of its containing block.
    Fixture f;
    PrLayoutFontStyle horizontal = prLayoutFontStyleDefault();
    horizontal.font = textFontOf(20);
    horizontal.lineHeight = prLayoutLineHeightPx(40);
    PrLayoutFontStyle vertical = horizontal;
    vertical.writingMode = PrLayoutWritingMode_VerticalRl;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block(), nullptr, nullptr, &horizontal);
    PrLayoutBoxStyle relative = block();
    relative.position = PrLayoutPosition_Relative;
    PrLayoutNode stage = f.element(root, relative, nullptr, nullptr, &horizontal);
    PrLayoutBoxStyle sized = block(100);
    sized.width = prLayoutLengthPx(200);
    PrLayoutNode container = f.element(stage, sized, nullptr, nullptr, &vertical);
    PrLayoutNode span = f.element(container, inlineBox(), nullptr, nullptr, &horizontal);
    f.layout(px(400, 400));
    CHECK(verified(f.tree));
    prLayoutNodeSetStyle(f.tree, container, f.style(sized, nullptr, nullptr, &horizontal));
    f.layout(px(400, 400));
    PrLayoutBoxStyle out = block(20);
    out.position = PrLayoutPosition_Absolute;
    PrLayoutNode absolute = f.element(span, out, nullptr, nullptr, &horizontal);
    f.layout(px(400, 400));
    CHECK(verified(f.tree));
    prLayoutNodeSetStyle(f.tree, container, f.style(sized, nullptr, nullptr, &vertical));
    f.layout(px(400, 400));
    CHECK(verified(f.tree));
    CHECK(f.bounds(absolute).bottom - f.bounds(absolute).top == 20.0f);
}

TEST_CASE("a paint keeps the recordings of the boxes with layers of their own where nothing they paint changed") {
    Fixture f;
    PrLayoutDecorationStyle white = background(PrColor{1, 1, 1, 1});
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block(), &white);
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    PrLayoutNode plain = f.element(root, block(10), &red);
    PrLayoutBoxStyle relative = block(10);
    relative.position = PrLayoutPosition_Relative;
    PrLayoutNode positioned = f.element(root, relative, &red);
    PrLayoutEffectStyle half = prLayoutEffectStyleDefault();
    half.opacity = 0.5f;
    PrLayoutNode faded = f.element(root, block(10), &red, &half);
    f.text(faded, "words");
    auto paint = [&](uint32_t width = 40, uint32_t height = 40) {
        f.layout(px(float(width), float(height)));
        Array<uint8_t> pixels = render(f.tree, width, height);
        CHECK(verified(f.tree));
        return pixels;
    };

    // The root and the box with opacity each record once, and then are cached. The positioned box paints whole in the
    // root's recording.
    paint();
    CHECK(prLayoutTreeStats(f.tree).layersRecorded == 2);
    paint();
    CHECK(prLayoutTreeStats(f.tree).layersRecorded == 0);
    CHECK(prLayoutTreeStats(f.tree).layersReused == 2);

    // A background in the root's flow records the root's layer again, as a background of the positioned box does.
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    prLayoutNodeSetStyle(f.tree, plain, f.style(block(10), &green));
    Array<uint8_t> pixels = paint();
    CHECK(prLayoutTreeStats(f.tree).layersRecorded == 1);
    CHECK(pixel(pixels, 40, 5, 5) == "0 255 0 255");
    prLayoutNodeSetStyle(f.tree, positioned, f.style(relative, &green));
    pixels = paint();
    CHECK(prLayoutTreeStats(f.tree).layersRecorded == 1);
    CHECK(pixel(pixels, 40, 5, 15) == "0 255 0 255");

    // Opacity applies around the recording, by a value of the layer's key that the play gives, and records nothing
    // again.
    PrLayoutEffectStyle most = prLayoutEffectStyleDefault();
    most.opacity = 0.75f;
    prLayoutNodeSetStyle(f.tree, faded, f.style(block(10), &red, &most));
    pixels = paint();
    CHECK(prLayoutTreeStats(f.tree).layersRecorded == 0);
    CHECK(pixel(pixels, 40, 39, 22) == "255 64 64 255");

    // A layout that moves a box with a layer keeps its recording, which is in its own space.
    prLayoutNodeSetStyle(f.tree, plain, f.style(block(12), &green));
    paint();
    CHECK(prLayoutTreeStats(f.tree).layersRecorded == 1);
    CHECK(prLayoutTreeStats(f.tree).layersReused == 1);

    // Full opacity paints the box in its parent's flow, which records the parent's again.
    prLayoutNodeSetStyle(f.tree, faded, f.style(block(10), &red));
    paint();
    CHECK(prLayoutTreeStats(f.tree).layersRecorded == 1);
    CHECK(prLayoutTreeStats(f.tree).layersReused == 0);
}

TEST_CASE("recording a box that paints whole again embeds the recordings of its block subtrees that did not change") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    PrLayoutNode first = kPrLayoutNodeNone;
    for (int s = 0; s < 3; ++s) {
        PrLayoutNode section = f.element(root, block());
        for (int b = 0; b < 40; ++b) {
            PrLayoutNode leaf = f.element(section, block(1), &red);
            if (s == 0 && b == 0)
                first = leaf;
        }
    }
    auto paint = [&]() {
        f.layout(px(40, 130));
        Array<uint8_t> pixels = render(f.tree, 40, 130);
        CHECK(verified(f.tree));
        return pixels;
    };
    // Each section is cached for each of its 2 phases, its blocks and its inline content, as it holds no floats. Its 40
    // leaves are in two runs, of 32 and 8, each cached for each phase, whether it draws or not. Each leaf draws a
    // background, so its block phase is cached too.
    paint();
    CHECK(prLayoutTreeStats(f.tree).subtreesRecorded == 3 * (2 + 2 * 2) + 3 * 40);

    // Changing one leaf's background re-records the root's layer, the leaf, its section's 2 phases, and the first run
    // of each phase. The other sections, the section's second run in each phase, and the 31 other leaves of the first
    // run are reused.
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    prLayoutNodeSetStyle(f.tree, first, f.style(block(1), &green));
    Array<uint8_t> pixels = paint();
    CHECK(prLayoutTreeStats(f.tree).layersRecorded == 1);
    CHECK(prLayoutTreeStats(f.tree).subtreesRecorded == 1 + 2 + 2);
    CHECK(prLayoutTreeStats(f.tree).subtreesReused == 2 * 2 + 2 + 31);
    CHECK(pixel(pixels, 40, 5, 0) == "0 255 0 255");
    CHECK(pixel(pixels, 40, 5, 60) == "255 0 0 255");

    // Sections that a change above them moves reuse their recordings at their new position, and so do the second runs
    // of the section that changed, whose leaves all moved.
    prLayoutNodeSetStyle(f.tree, first, f.style(block(3), &green));
    pixels = paint();
    CHECK(prLayoutTreeStats(f.tree).subtreesReused == 2 * 2 + 2 + 31);
    CHECK(pixel(pixels, 40, 5, 2) == "0 255 0 255");
    CHECK(pixel(pixels, 40, 5, 121) == "255 0 0 255");
    CHECK(pixel(pixels, 40, 5, 123) == "0 0 0 0");
}

TEST_CASE("a positioned box without a layer reuses its cached recording when a sibling changes") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    PrLayoutBoxStyle relative = block(10);
    relative.position = PrLayoutPosition_Relative;
    Array<PrLayoutNode> cards;
    for (int i = 0; i < 4; ++i)
        cards.push(f.element(root, relative, &red));
    auto paint = [&]() {
        f.layout(px(40, 40));
        Array<uint8_t> pixels = render(f.tree, 40, 40);
        CHECK(verified(f.tree));
        return pixels;
    };
    paint();
    CHECK(prLayoutTreeStats(f.tree).subtreesRecorded == 4);

    // Changing one card re-records the root's layer and that card. The other three replay from cache.
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    prLayoutNodeSetStyle(f.tree, cards[1], f.style(relative, &green));
    Array<uint8_t> pixels = paint();
    CHECK(prLayoutTreeStats(f.tree).layersRecorded == 1);
    CHECK(prLayoutTreeStats(f.tree).subtreesRecorded == 1);
    CHECK(prLayoutTreeStats(f.tree).subtreesReused == 3);
    CHECK(pixel(pixels, 40, 5, 15) == "0 255 0 255");
    CHECK(pixel(pixels, 40, 5, 25) == "255 0 0 255");
}

TEST_CASE("a layout shapes the inline formatting contexts that changed, and nothing else") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle span = prLayoutBoxStyleDefault();
    span.display = PrLayoutDisplay_Inline;
    Array<PrLayoutNode> texts;
    for (int p = 0; p < 64; ++p) {
        PrLayoutNode paragraph = f.element(root, block());
        texts.push(f.text(paragraph, "Some words that break across lines "));
        PrLayoutNode inner = f.element(paragraph, span);
        f.text(inner, "and more words in a span");
    }
    f.layout(px(120, 600));
    CHECK(prLayoutTreeStats(f.tree).inlinesShaped == 64);
    CHECK(verified(f.tree));

    // What changed is shaped again, and nothing else.
    for (uint32_t i = 0; i < texts.count(); i += 2)
        prLayoutNodeSetText(f.tree, texts[i], "Other words, which break otherwise ");
    f.layout(px(120, 600));
    CHECK(prLayoutTreeStats(f.tree).inlinesShaped == 32);
    CHECK(verified(f.tree));

    // A new width shapes nothing.
    f.layout(px(90, 600));
    CHECK(prLayoutTreeStats(f.tree).inlinesShaped == 0);
    CHECK(verified(f.tree));

    // A paragraph's font is its own text's, which is shaped again, once.
    PrLayoutFontStyle large = prLayoutFontStyleDefault();
    large.font = textFontOf(40);
    PrLayoutNode paragraph = prLayoutNodeParent(f.tree, texts[1]);
    prLayoutNodeSetStyle(f.tree, paragraph, f.style(block(), nullptr, nullptr, &large));
    f.layout(px(90, 600));
    CHECK(prLayoutTreeStats(f.tree).inlinesShaped == 1);
    CHECK(verified(f.tree));
}

TEST_CASE("what paints and hit tests keep of the fragments a layout replaces is freed with them") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    PrLayoutNode leaf = kPrLayoutNodeNone;
    for (int s = 0; s < 3; ++s) {
        PrLayoutNode section = f.element(root, block());
        for (int b = 0; b < 40; ++b) {
            leaf = f.element(section, block(1), &red);
            f.text(leaf, "words");
        }
    }
    // The last section is laid out and recorded again each time, in every phase, and hit tested.
    auto cycle = [&](float height) {
        prLayoutNodeSetStyle(f.tree, leaf, f.style(block(height), &red));
        f.layout(px(40, 200));
        prLayoutSceneRelease(prLayoutTreeScene(f.tree));
        PrLayoutNode hit = kPrLayoutNodeNone;
        prLayoutTreeHitTest(f.tree, px(5, 100), &hit, 1);
    };
    cycle(2);
    cycle(1);
    size_t live = prMemoryLiveCount();
    for (int i = 0; i < 4; ++i) {
        cycle(2);
        cycle(1);
    }
    CHECK(prMemoryLiveCount() == live);
    CHECK(verified(f.tree));
}

TEST_CASE("a compositor plays a scene with its tracks' effects, and no paint") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    PrLayoutEffectStyle layer = prLayoutEffectStyleDefault();
    layer.layer = true;
    PrLayoutNode box = f.element(root, block(10), &red, &layer);
    f.layout(px(20, 20));
    const PrLayoutScene* scene = prLayoutTreeScene(f.tree);
    CHECK(prLayoutSceneLayerCount(scene) == 2);
    CHECK(prLayoutSceneHasLayer(scene, box));

    // The box fades out over a second.
    PrLayoutKeyframe frames[2] = {};
    frames[0].offset = 0;
    frames[0].opacity = 1;
    frames[0].easing = prLayoutEasingLinear();
    frames[1].offset = 1;
    frames[1].opacity = 0;
    frames[1].easing = prLayoutEasingLinear();
    PrLayoutTrack track{};
    track.node = box;
    track.effect = PrLayoutEffect_Opacity;
    track.playback = prLayoutPlaybackDefault();
    track.playback.startTime = 0;
    track.timing = prLayoutEffectTimingDefault();
    track.timing.duration = 1000;
    track.keyframes = frames;
    track.keyframeCount = 2;

    Host host;
    PrLayoutCompositorDesc desc{.context = &host, .clock = &host.clock, .present = hostPresent, .target = hostTarget};
    PrLayoutCompositor* compositor = prLayoutCompositorCreate(&desc);
    prLayoutCompositorFrame(compositor);
    CHECK(host.presented == 0);
    CHECK_FALSE(prLayoutCompositorWantsFrame(compositor));
    commitTree(compositor, f.tree, scene, 0, 0, &track, 1, host.clock.at(0));
    prLayoutSceneRelease(scene);
    // A commit wants a frame, and so does a track that moves as the clock advances.
    CHECK(prLayoutCompositorWantsFrame(compositor));
    prLayoutCompositorFrame(compositor);
    CHECK(pixel(host.pixels, 20, 5, 5) == "255 0 0 255");
    CHECK(prLayoutCompositorWantsFrame(compositor));
    host.now = 500;
    prLayoutCompositorFrame(compositor);
    CHECK(pixel(host.pixels, 20, 5, 5) == "128 0 0 128");
    CHECK(prLayoutCompositorStats(compositor).sampled == 1);
    // After the track ends, the scene's own opacity applies, and nothing moves.
    host.now = 2000;
    prLayoutCompositorFrame(compositor);
    CHECK(pixel(host.pixels, 20, 5, 5) == "255 0 0 255");
    CHECK(prLayoutCompositorStats(compositor).frames == 3);
    CHECK_FALSE(prLayoutCompositorWantsFrame(compositor));

    // At four frames a second, the track wants no frame between its ticks, and names the next.
    track.frameRate = 4;
    track.playback.startTime = 2000;
    scene = prLayoutTreeScene(f.tree);
    commitTree(compositor, f.tree, scene, 0, 0, &track, 1, host.clock.at(0));
    prLayoutSceneRelease(scene);
    host.now = 2010;
    prLayoutCompositorFrame(compositor);
    CHECK(pixel(host.pixels, 20, 5, 5) == "255 0 0 255");
    CHECK_FALSE(prLayoutCompositorWantsFrame(compositor));
    CHECK(prLayoutCompositorFrameTime(compositor) == host.clock.at(2250));
    host.now = 2249;
    CHECK_FALSE(prLayoutCompositorWantsFrame(compositor));
    host.now = 2260;
    CHECK(prLayoutCompositorWantsFrame(compositor));
    prLayoutCompositorFrame(compositor);
    CHECK(pixel(host.pixels, 20, 5, 5) == "191 0 0 191");
    CHECK(prLayoutCompositorFrameTime(compositor) == host.clock.at(2500));

    // A scrolled track moves as its container scrolls, not as the clock advances, whose times are not its timeline's.
    track.frameRate = 0;
    track.scrolled = true;
    track.scroll = PrLayoutTrackScroll{
        .container = kPrLayoutNodeNone,
        .vertical = true,
        .flipped = false,
        .start = 0,
        .end = 100,
        .limit = 100,
    };
    track.timing.duration = 100;
    scene = prLayoutTreeScene(f.tree);
    commitTree(compositor, f.tree, scene, 0, 0, &track, 1, host.clock.at(0));
    prLayoutSceneRelease(scene);
    prLayoutCompositorFrame(compositor);
    CHECK_FALSE(prLayoutCompositorWantsFrame(compositor));
    prLayoutCompositorDestroy(compositor);
}

TEST_CASE("a compositor with a thread presents frames while the caller's thread commits" *
        doctest::skip(!prThreadSupported())) {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    PrLayoutNode box = f.element(root, block(10), &green);
    Host host;
    PrLayoutCompositorDesc desc{
        .context = &host,
        .clock = &host.clock,
        .present = [](void* PR_NULLABLE, const PrDrawPlay*, PrColor16) {},
        .target = hostTarget,
        .interval = 1,
    };
    PrLayoutCompositor* compositor = prLayoutCompositorCreate(&desc);
    PrLayoutScrollFn apply = addScroll;
    uint32_t applied = 0;
    for (uint32_t i = 0; i < 20; ++i) {
        // The page is taller than the viewport, and the caller's thread scrolls it as a user would.
        prLayoutNodeSetStyle(f.tree, box, f.style(block(float(25 + i)), &green));
        f.layout(px(20, 20));
        const PrLayoutScene* scene = prLayoutTreeScene(f.tree);
        commitTree(compositor, f.tree, scene, 0, applied);
        prLayoutSceneRelease(scene);
        prLayoutCompositorScrollAt(compositor, 0, px(5, 5), px(0, 1), PrLayoutWheelPhase_Unknown, false,
            prClockNow(&host.clock));
        applied = prLayoutCompositorTakeScrolls(compositor, &kPresented, 1, apply, f.tree);
    }
    CHECK(scrollOf(f.tree, kPrLayoutNodeNone).y > 0.0f);
    while (prLayoutCompositorStats(compositor).frames < 3) {
    }
    CHECK(prLayoutCompositorStats(compositor).commits == 20);
    prLayoutCompositorDestroy(compositor);
}

TEST_CASE("a client's scroll that no commit has carried yet and the compositor's scroll meanwhile both stay") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    for (uint32_t i = 0; i < 10; ++i)
        f.element(root, block(10));
    f.layout(px(20, 20));
    Host host;
    PrLayoutCompositorDesc desc{.context = &host, .clock = &host.clock, .present = hostPresent, .target = hostTarget};
    PrLayoutCompositor* compositor = prLayoutCompositorCreate(&desc);
    const PrLayoutScene* scene = prLayoutTreeScene(f.tree);
    commitTree(compositor, f.tree, scene, 0, 0);
    // The client scrolls itself to 30, and the user scrolls by 10 in the compositor before a commit carries the 30.
    prLayoutNodeSetScroll(f.tree, kPrLayoutNodeNone, scrollPx(0, 30));
    prLayoutCompositorScrollAt(compositor, 0, px(5, 5), px(0, 10), PrLayoutWheelPhase_Unknown, false,
        prClockNow(&host.clock));
    // The client takes the compositor's scroll on top of its own.
    uint32_t applied = prLayoutCompositorTakeScrolls(compositor, &kPresented, 1, addScroll, f.tree);
    CHECK(float(prLayoutScrollVecToPx(prLayoutNodeScroll(f.tree, kPrLayoutNodeNone)).y) == 40);
    commitTree(compositor, f.tree, scene, 0, applied);
    // The compositor shows the client's 40, so a scroll back to the top moves it all the way.
    CHECK(prLayoutUnitToPx(prLayoutCompositorScroll(compositor, 0, kPrLayoutNodeNone, px(0, -100)).y) == -40);
    prLayoutSceneRelease(scene);
    prLayoutCompositorDestroy(compositor);
}

TEST_CASE("a compositor's scroll that a commit's smaller range cuts short moves back from where the range stops it") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode children[10];
    for (PrLayoutNode& child : children)
        child = f.element(root, block(10));
    f.layout(px(20, 20));
    Host host;
    PrLayoutCompositorDesc desc{.context = &host, .clock = &host.clock, .present = hostPresent, .target = hostTarget};
    PrLayoutCompositor* compositor = prLayoutCompositorCreate(&desc);
    auto commit = [&](uint32_t applied) {
        const PrLayoutScene* scene = prLayoutTreeScene(f.tree);
        commitTree(compositor, f.tree, scene, 0, applied);
        prLayoutSceneRelease(scene);
    };
    commit(0);
    // The user scrolls by 70 of the range of 80, and the content shrinks to a range of 10 before the client takes it.
    prLayoutCompositorScrollAt(compositor, 0, px(5, 5), px(0, 70), PrLayoutWheelPhase_Unknown, false,
        prClockNow(&host.clock));
    for (PrLayoutNode child : children)
        prLayoutNodeSetStyle(f.tree, child, f.style(block(3)));
    f.layout(px(20, 20));
    commit(0);
    CHECK(prLayoutUnitToPx(prLayoutCompositorScroll(compositor, 0, kPrLayoutNodeNone, px(0, 0)).y) == 0);
    // A scroll back by 5 moves the 10 that the frame shows to 5, which the client then takes.
    CHECK(prLayoutUnitToPx(prLayoutCompositorScroll(compositor, 0, kPrLayoutNodeNone, px(0, -5)).y) == -5);
    prLayoutCompositorTakeScrolls(compositor, &kPresented, 1, addScroll, f.tree);
    CHECK(float(prLayoutScrollVecToPx(prLayoutNodeScroll(f.tree, kPrLayoutNodeNone)).y) == 5);
    prLayoutCompositorDestroy(compositor);
}

TEST_CASE("a compositor's own scroll stays on top of the client's offset that scroll anchoring adjusted") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode first = f.element(root, block(10));
    for (uint32_t i = 0; i < 10; ++i)
        f.element(root, block(10));
    f.layout(px(20, 20));
    Host host;
    PrLayoutCompositorDesc desc{
        .context = &host,
        .clock = &host.clock,
        .present = hostPresent,
        .target = hostTarget,
        .wantFrame = hostWantFrame,
    };
    PrLayoutCompositor* compositor = prLayoutCompositorCreate(&desc);
    PrLayoutScrollFn apply = addScroll;
    auto commit = [&](uint32_t applied) {
        const PrLayoutScene* scene = prLayoutTreeScene(f.tree);
        commitTree(compositor, f.tree, scene, 0, applied);
        prLayoutSceneRelease(scene);
    };
    commit(0);
    // The client applies the user's first scroll, and the user scrolls on before the client takes it.
    prLayoutCompositorScrollAt(compositor, 0, px(5, 5), px(0, 30), PrLayoutWheelPhase_Unknown, false,
        prClockNow(&host.clock));
    uint32_t applied = prLayoutCompositorTakeScrolls(compositor, &kPresented, 1, apply, f.tree);
    f.layout(px(20, 20));
    commit(applied);
    prLayoutCompositorScrollAt(compositor, 0, px(5, 5), px(0, 10), PrLayoutWheelPhase_Unknown, false,
        prClockNow(&host.clock));
    // The block above grows, and anchoring moves the client's offset with what it shows.
    prLayoutNodeSetStyle(f.tree, first, f.style(block(15)));
    f.layout(px(20, 20));
    CHECK(scrollOf(f.tree, kPrLayoutNodeNone).y == 35);
    commit(applied);
    // The compositor's scroll that the client has yet to take moves the anchored offset on, and taking it moves the
    // client's offset by as much.
    prLayoutCompositorTakeScrolls(compositor, &kPresented, 1, apply, f.tree);
    CHECK(scrollOf(f.tree, kPrLayoutNodeNone).y == 45);
    prLayoutCompositorDestroy(compositor);
}

TEST_CASE("the wheel waits over a box whose wheel blocks and what its descendants reach, one sequence at a time") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutColorStyle blocking = prLayoutColorStyleDefault();
    blocking.wheelEvents = PrLayoutWheelEvents_Blocking;
    PrLayoutBoxStyle box = block(10);
    PrLayoutStyle record = prLayoutStyleDefault();
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
    record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(f.tree, &blocking);
    PrLayoutNode waits = prLayoutNodeCreateElement(f.tree, root, prLayoutStyleIntern(f.tree, &record));
    // The child overflows its parent, and the region holds it.
    f.element(waits, block(14));
    f.element(root, block(20));
    f.layout(px(20, 20));
    Host host;
    PrLayoutCompositorDesc desc{.context = &host, .clock = &host.clock, .present = hostPresent, .target = hostTarget};
    PrLayoutCompositor* compositor = prLayoutCompositorCreate(&desc);
    auto commit = [&] {
        const PrLayoutScene* scene = prLayoutTreeScene(f.tree);
        commitTree(compositor, f.tree, scene, 0, 0);
        prLayoutSceneRelease(scene);
    };
    commit();

    // A sequence keeps what its first wheel decided until the client releases it, and a pause starts a new one.
    CHECK(prLayoutCompositorWheelBlocks(compositor, 0, px(5, 5), PrLayoutWheelPhase_Unknown, prClockNow(&host.clock)));
    host.now = 100;
    CHECK(prLayoutCompositorWheelBlocks(compositor, 0, px(5, 5), PrLayoutWheelPhase_Unknown, prClockNow(&host.clock)));
    prLayoutCompositorReleaseWheel(compositor);
    host.now = 200;
    CHECK_FALSE(prLayoutCompositorWheelBlocks(compositor, 0, px(5, 5), PrLayoutWheelPhase_Unknown,
        prClockNow(&host.clock)));
    host.now = 200 + kPrLayoutWheelSequenceGap + 1;
    CHECK(prLayoutCompositorWheelBlocks(compositor, 0, px(5, 5), PrLayoutWheelPhase_Unknown, prClockNow(&host.clock)));
    // A wheel at another point starts a new sequence. The child's overflow is in the region, and past it is not.
    CHECK(prLayoutCompositorWheelBlocks(compositor, 0, px(5, 12), PrLayoutWheelPhase_Unknown, prClockNow(&host.clock)));
    CHECK_FALSE(prLayoutCompositorWheelBlocks(compositor, 0, px(5, 17), PrLayoutWheelPhase_Unknown,
        prClockNow(&host.clock)));

    // The region scrolls with its container.
    CHECK(prLayoutCompositorScrollAt(compositor, 0, px(5, 5), px(0, 10), PrLayoutWheelPhase_Unknown, false,
        prClockNow(&host.clock)));
    CHECK_FALSE(prLayoutCompositorWheelBlocks(compositor, 0, px(5, 12), PrLayoutWheelPhase_Unknown,
        prClockNow(&host.clock)));
    CHECK(prLayoutCompositorWheelBlocks(compositor, 0, px(5, 2), PrLayoutWheelPhase_Unknown, prClockNow(&host.clock)));

    // A tree whose wheel blocks over the whole viewport blocks everywhere in it.
    prLayoutTreeSetViewportWheelEvents(f.tree, PrLayoutWheelEvents_Blocking);
    commit();
    CHECK(prLayoutCompositorWheelBlocks(compositor, 0, px(5, 18), PrLayoutWheelPhase_Unknown, prClockNow(&host.clock)));
    prLayoutCompositorDestroy(compositor);
}

TEST_CASE("over a positioned box that lies over a scroll container, the wheel waits for the client for its whole sequence") {
    // A scroll container, and after it a relatively positioned box that paints nothing, moved up over its left half.
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle scroller = block(100);
    scroller.width = prLayoutLengthPx(200);
    scroller.overflowY = PrLayoutOverflow_Auto;
    PrLayoutNode container = f.element(root, scroller);
    f.element(container, block(300));
    PrLayoutBoxStyle over = block(100);
    over.width = prLayoutLengthPx(100);
    over.position = PrLayoutPosition_Relative;
    over.inset[PrRectSide_Top] = prLayoutLengthPx(-100);
    f.element(root, over);
    f.element(root, block(1000));
    f.layout(px(300, 300));
    Host host;
    PrLayoutCompositorDesc desc{.context = &host, .clock = &host.clock, .present = hostPresent, .target = hostTarget};
    PrLayoutCompositor* compositor = prLayoutCompositorCreate(&desc);
    const PrLayoutScene* scene = prLayoutTreeScene(f.tree);
    commitTree(compositor, f.tree, scene, 0, 0);
    prLayoutSceneRelease(scene);
    // The client's release does not let the rest of a covered sequence scroll in the compositor. Beside the box, the
    // wheel scrolls the container without waiting.
    CHECK(prLayoutCompositorWheelBlocks(compositor, 0, px(50, 50), PrLayoutWheelPhase_Unknown,
        prClockNow(&host.clock)));
    prLayoutCompositorReleaseWheel(compositor);
    host.now = 100;
    CHECK(prLayoutCompositorWheelBlocks(compositor, 0, px(50, 50), PrLayoutWheelPhase_Unknown,
        prClockNow(&host.clock)));
    CHECK_FALSE(prLayoutCompositorWheelBlocks(compositor, 0, px(150, 50), PrLayoutWheelPhase_Unknown,
        prClockNow(&host.clock)));
    CHECK(prLayoutCompositorScrollAt(compositor, 0, px(150, 50), px(0, 10), PrLayoutWheelPhase_Unknown, false,
        prClockNow(&host.clock)));
    prLayoutCompositorDestroy(compositor);
}

TEST_CASE("a compositor hands the client the scrolls of a container whose offset drives what it cannot compute") {
    // A container that shows red at its top and green below, with 20px of range, over 40px of the viewport's range.
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle scroller = block(20);
    scroller.overflowY = PrLayoutOverflow_Auto;
    PrLayoutNode container = f.element(root, scroller);
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    f.element(container, block(10), &red);
    f.element(container, block(30), &green);
    f.element(root, block(40));
    f.layout(px(20, 20));
    Host host;
    PrLayoutCompositorDesc desc{
        .context = &host,
        .clock = &host.clock,
        .present = hostPresent,
        .target = hostTarget,
        .wantFrame = hostWantFrame,
    };
    PrLayoutCompositor* compositor = prLayoutCompositorCreate(&desc);
    Array<PrLayoutScroll> handed;
    PrLayoutScrollFn apply = [](void* PR_NULLABLE context, const PrLayoutScroll* scroll) {
        static_cast<Array<PrLayoutScroll>*>(context)->push(*scroll);
    };
    uint32_t applied = 0;
    // The client takes the compositor's scrolls, adds them to its offsets, and commits.
    auto update = [&] {
        handed.clear();
        applied = prLayoutCompositorTakeScrolls(compositor, &kPresented, 1, apply, &handed);
        for (const PrLayoutScroll& scroll : handed)
            addScroll(f.tree, &scroll);
        f.layout(px(20, 20));
        const PrLayoutScene* scene = prLayoutTreeScene(f.tree);
        commitTree(compositor, f.tree, scene, 0, applied);
        prLayoutSceneRelease(scene);
    };
    // What the client took for `node`, which is all of the container's if it is dependent.
    auto handedTo = [&](PrLayoutNode node) {
        for (const PrLayoutScroll& scroll : handed) {
            if (scroll.node == node)
                return scroll;
        }
        return PrLayoutScroll{.node = node};
    };
    auto shown = [&] {
        prLayoutCompositorFrame(compositor);
        return pixel(host.pixels, 20, 5, 5);
    };
    update();

    // The compositor scrolls the container, and the client comes to depend on its offset before it takes the scroll.
    // Frames show the client's offset, which the rest of its scene is drawn at, until the client takes the scroll and
    // commits it.
    CHECK(prLayoutCompositorScrollAt(compositor, 0, px(5, 5), px(0, 10), PrLayoutWheelPhase_Unknown, false,
        prClockNow(&host.clock)));
    CHECK(shown() == "0 255 0 255");
    prLayoutTreeSetDependentScrolls(f.tree, &container, 1);
    f.layout(px(20, 20));
    const PrLayoutScene* scene = prLayoutTreeScene(f.tree);
    commitTree(compositor, f.tree, scene, 0, applied);
    prLayoutSceneRelease(scene);
    CHECK(shown() == "255 0 0 255");
    update();
    CHECK(float(prLayoutScrollVecToPx(prLayoutNodeScroll(f.tree, container)).y) == 10);
    CHECK(shown() == "0 255 0 255");

    // A wheel over the container does not wait. The container takes what it can of the scroll for the client, which no
    // frame shows until the client commits it, and the rest passes on to the viewport, which the compositor moves.
    host.now = 1000;
    CHECK_FALSE(prLayoutCompositorWheelBlocks(compositor, 0, px(5, 5), PrLayoutWheelPhase_Unknown,
        prClockNow(&host.clock)));
    CHECK(prLayoutCompositorScrollAt(compositor, 0, px(5, 5), px(0, 15), PrLayoutWheelPhase_Unknown, false,
        prClockNow(&host.clock)));
    CHECK(prLayoutCompositorHasScrolls(compositor, &kPresented, 1));
    CHECK(shown() == "0 255 0 255");
    update();
    CHECK(handedTo(container).delta == scrollPx(0, 10));
    CHECK_FALSE(handedTo(container).smooth);
    CHECK(handedTo(kPrLayoutNodeNone).delta == scrollPx(0, 5));
    CHECK(float(prLayoutScrollVecToPx(prLayoutNodeScroll(f.tree, container)).y) == 20);
    host.now = 2000;
    CHECK(prLayoutCompositorScrollAt(compositor, 0, px(5, 5), px(0, 15), PrLayoutWheelPhase_Unknown, false,
        prClockNow(&host.clock)));
    update();
    CHECK(handedTo(container).delta == scrollPx(0, 0));
    CHECK(handedTo(kPrLayoutNodeNone).delta == scrollPx(0, 15));
    CHECK(prLayoutCompositorScroll(compositor, 0, container, px(0, -5)) == px(0, -5));
    CHECK(prLayoutCompositorScroll(compositor, 0, kPrLayoutNodeNone, px(0, -20)) == px(0, -20));
    update();
    CHECK(float(prLayoutScrollVecToPx(prLayoutNodeScroll(f.tree, container)).y) == 15);

    // A smooth scroll of the container that runs as it becomes dependent hands the client the rest of it, which the
    // client goes on with smoothly.
    prLayoutTreeSetDependentScrolls(f.tree, nullptr, 0);
    update();
    host.now = 3000;
    CHECK(prLayoutCompositorScrollAt(compositor, 0, px(5, 5), px(0, -15), PrLayoutWheelPhase_Unknown, true,
        prClockNow(&host.clock)));
    host.now = 3020;
    prLayoutCompositorFrame(compositor);
    update();
    PrLayoutScrollVec glided = handedTo(container).delta;
    CHECK(glided.y < 0);
    CHECK(glided.y > scrollPx(0, -15).y);
    prLayoutTreeSetDependentScrolls(f.tree, &container, 1);
    update();
    // The frame that hands the rest over asks the host for another, whose update takes it.
    host.now = 3040;
    uint32_t wanted = host.wanted;
    prLayoutCompositorFrame(compositor);
    CHECK(prLayoutCompositorHasScrolls(compositor, &kPresented, 1));
    CHECK(host.wanted > wanted);
    update();
    CHECK(handedTo(container).smooth);
    CHECK(glided + handedTo(container).delta == scrollPx(0, -15));
    host.now = 4000;
    prLayoutCompositorFrame(compositor);
    CHECK_FALSE(prLayoutCompositorHasScrolls(compositor, &kPresented, 1));

    // A smooth scroll handed over to a container that the client no longer depends on by its next commit shows in the
    // compositor's frames at once, so the client applies it at once.
    host.now = 5000;
    CHECK(prLayoutCompositorScrollAt(compositor, 0, px(5, 5), px(0, 10), PrLayoutWheelPhase_Unknown, true,
        prClockNow(&host.clock)));
    prLayoutTreeSetDependentScrolls(f.tree, nullptr, 0);
    f.layout(px(20, 20));
    scene = prLayoutTreeScene(f.tree);
    commitTree(compositor, f.tree, scene, 0, applied);
    prLayoutSceneRelease(scene);
    CHECK(shown() == "0 255 0 255");
    update();
    CHECK(handedTo(container).delta == scrollPx(0, 10));
    CHECK_FALSE(handedTo(container).smooth);

    // Movement that waits for the client keeps within a range that shrinks before the client takes it, and a later
    // scroll goes on from the container's end, chaining all of itself past it.
    prLayoutTreeSetDependentScrolls(f.tree, &container, 1);
    update();
    CHECK(float(prLayoutScrollVecToPx(prLayoutNodeScroll(f.tree, container)).y) == 10);
    CHECK(prLayoutCompositorScroll(compositor, 0, container, px(0, 10)) == px(0, 10));
    PrLayoutBoxStyle shorter = block(15);
    prLayoutNodeSetStyle(f.tree, prLayoutNodeLastChild(f.tree, container), f.style(shorter));
    f.layout(px(20, 20));
    scene = prLayoutTreeScene(f.tree);
    commitTree(compositor, f.tree, scene, 0, applied);
    prLayoutSceneRelease(scene);
    host.now = 6000;
    CHECK(prLayoutCompositorScrollAt(compositor, 0, px(5, 5), px(0, 4), PrLayoutWheelPhase_Unknown, false,
        prClockNow(&host.clock)));
    update();
    CHECK(handedTo(container).delta == scrollPx(0, 0));
    CHECK(handedTo(kPrLayoutNodeNone).delta == scrollPx(0, 4));
    PrLayoutScrollInfo info{};
    REQUIRE(prLayoutNodeScrollInfo(f.tree, container, &info));
    CHECK(float(prLayoutScrollVecToPx(info.offset).y) == 5);

    // A dependent viewport takes what its containers pass on for the client, and the compositor moves the containers.
    PrLayoutNode viewport = kPrLayoutNodeNone;
    prLayoutTreeSetDependentScrolls(f.tree, &viewport, 1);
    update();
    host.now = 7000;
    CHECK_FALSE(prLayoutCompositorWheelBlocks(compositor, 0, px(5, 5), PrLayoutWheelPhase_Unknown,
        prClockNow(&host.clock)));
    CHECK(prLayoutCompositorScrollAt(compositor, 0, px(5, 5), px(0, -10), PrLayoutWheelPhase_Unknown, false,
        prClockNow(&host.clock)));
    update();
    CHECK(handedTo(container).delta == scrollPx(0, -5));
    CHECK(handedTo(kPrLayoutNodeNone).delta == scrollPx(0, -4));
    prLayoutCompositorDestroy(compositor);
}

TEST_CASE("a scroll container whose overscroll behavior contains a scroll keeps what it cannot take from the viewport") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle scroller = block(10);
    scroller.overflowY = PrLayoutOverflow_Scroll;
    scroller.overscrollY = PrLayoutOverscroll_Contain;
    PrLayoutNode s = f.element(root, scroller);
    f.element(s, block(20));
    f.element(root, block(40));
    f.layout(px(20, 20));
    PrLayoutScrollInfo info{};
    REQUIRE(prLayoutNodeScrollInfo(f.tree, s, &info));
    CHECK(info.chainAxes == PrLayoutScrollFlag_X);
    Host host;
    PrLayoutCompositorDesc desc{.context = &host, .clock = &host.clock, .present = hostPresent, .target = hostTarget};
    PrLayoutCompositor* compositor = prLayoutCompositorCreate(&desc);
    const PrLayoutScene* scene = prLayoutTreeScene(f.tree);
    commitTree(compositor, f.tree, scene, 0, 0);
    prLayoutSceneRelease(scene);
    // The container takes 10 of the 30 and keeps the rest from the viewport. Past the container, the viewport scrolls.
    CHECK(prLayoutCompositorScrollAt(compositor, 0, px(5, 5), px(0, 30), PrLayoutWheelPhase_Unknown, false,
        prClockNow(&host.clock)));
    Array<PrLayoutScroll> taken;
    PrLayoutScrollFn record = [](void* PR_NULLABLE context, const PrLayoutScroll* scroll) {
        static_cast<Array<PrLayoutScroll>*>(context)->push(*scroll);
    };
    prLayoutCompositorTakeScrolls(compositor, &kPresented, 1, record, &taken);
    REQUIRE(taken.count() == 1);
    CHECK(taken[0].node == s);
    CHECK(float(prLayoutScrollVecToPx(taken[0].delta).y) == 10);
    CHECK(prLayoutCompositorScrollAt(compositor, 0, px(5, 15), px(0, 30), PrLayoutWheelPhase_Unknown, false,
        prClockNow(&host.clock)));
    taken.clear();
    prLayoutCompositorTakeScrolls(compositor, &kPresented, 1, record, &taken);
    REQUIRE(taken.count() == 1);
    CHECK(taken[0].node == kPrLayoutNodeNone);
    prLayoutCompositorDestroy(compositor);
}

// A window of a longer content (prLayoutNodeSetVirtualScroll): a container 40px tall, whose four blocks of 20px, red,
// green, blue and white, stand for a content 100M px long, which no unit reaches across, laid out from 50M px in.
struct Window {
    static constexpr double kLong = 100'000'000;
    static constexpr double kBase = 50'000'000;
    Fixture f;
    PrLayoutNode s = kPrLayoutNodeNone;
    PrLayoutNode blocks[4] = {};

    Window(float width = 20, float height = 40) {
        PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
        PrLayoutBoxStyle scroller = block(height);
        scroller.width = prLayoutLengthPx(width);
        scroller.overflowY = PrLayoutOverflow_Scroll;
        s = f.element(root, scroller);
        const PrColor colors[] = {{1, 0, 0, 1}, {0, 1, 0, 1}, {0, 0, 1, 1}, {1, 1, 1, 1}};
        for (uint32_t i = 0; i < 4; ++i) {
            PrLayoutDecorationStyle fill = background(colors[i]);
            blocks[i] = f.element(s, block(20), &fill);
        }
        place(kBase);
        f.layout(px(width, height));
    }

    // Lays out the blocks from `base` px into the longer content.
    void place(double base) {
        prLayoutNodeSetVirtualScroll(f.tree, s, PrLayoutVirtualScroll{
            .axes = PrLayoutScrollFlag_Y,
            .end = at(kLong),
            .base = at(base),
        });
    }

    static PrLayoutScrollVec at(double y) {
        return prLayoutScrollVecFromPx(PrDVec2{0, y});
    }

    PrLayoutScrollInfo info() {
        PrLayoutScrollInfo out{};
        REQUIRE(prLayoutNodeScrollInfo(f.tree, s, &out));
        return out;
    }
};

TEST_CASE("a window of a longer content scrolls over all of it, and what it lays out moves by the offset less its base") {
    Window w;
    PrLayoutScrollInfo info = w.info();
    CHECK(info.range.top == 0);
    CHECK(info.range.bottom == Window::at(Window::kLong - 40).y);
    CHECK(info.offset == PrLayoutScrollVec{});

    // An offset in the window shows what is laid out there.
    prLayoutNodeSetScroll(w.f.tree, w.s, Window::at(Window::kBase + 20));
    CHECK(prLayoutNodeScroll(w.f.tree, w.s) == Window::at(Window::kBase + 20));
    CHECK(w.info().offset == Window::at(Window::kBase + 20));
    CHECK(w.f.bounds(w.blocks[1]).top == 0);
    CHECK(pixel(render(w.f.tree, 20, 40), 20, 10, 10) == "0 255 0 255");

    // A new base leaves the offset as it is, and moves what is laid out under it.
    w.place(Window::kBase + 20);
    w.f.layout(px(20, 40));
    CHECK(prLayoutNodeScroll(w.f.tree, w.s) == Window::at(Window::kBase + 20));
    CHECK(w.f.bounds(w.blocks[0]).top == 0);
    CHECK(pixel(render(w.f.tree, 20, 40), 20, 10, 10) == "255 0 0 255");

    // Past what is laid out, the offset holds, and the container shows the end of what it lays out.
    prLayoutNodeSetScroll(w.f.tree, w.s, Window::at(Window::kBase + 1000));
    CHECK(w.info().offset == Window::at(Window::kBase + 1000));
    CHECK(w.f.bounds(w.blocks[2]).top == 0);
    Array<uint8_t> past = render(w.f.tree, 20, 40);
    CHECK(pixel(past, 20, 10, 10) == "0 0 255 255");
    CHECK(pixel(past, 20, 10, 30) == "255 255 255 255");

    // The tree gives a scene the offset in the longer content, and a scene played at an offset shows the window there.
    const PrLayoutScene* scene = prLayoutTreeScene(w.f.tree);
    Array<PrLayoutSceneScroll> scrolls = treeScrolls(w.f.tree, scene);
    REQUIRE(scrolls.count() == 2);
    CHECK(scrolls[1].offset == Window::at(Window::kBase + 1000));
    PrLayoutSceneScroll offset{w.s, Window::at(Window::kBase + 30)};
    PrLayoutScenePlayOptions options = prLayoutScenePlayOptionsDefault();
    options.scrolls = &offset;
    options.scrollCount = 1;
    PrLayoutPlayer* player = prLayoutPlayerCreate();
    PrDrawPlay play = prLayoutScenePlay(scene, player, &options);
    Array<uint8_t> played(20 * 40 * 4);
    PrPixels into{played.data(), size_t(20) * 4, {20, 40}};
    REQUIRE(harnessRenderPlay(play, into) == PrStatus_Ok);
    prLayoutPlayerDestroy(player);
    prLayoutSceneRelease(scene);
    CHECK(pixel(played, 20, 10, 5) == "255 0 0 255");
    CHECK(pixel(played, 20, 10, 15) == "0 255 0 255");
    CHECK(verified(w.f.tree));

    // As the whole content again, the container scrolls over what it lays out.
    prLayoutNodeSetVirtualScroll(w.f.tree, w.s, PrLayoutVirtualScroll{});
    info = w.info();
    CHECK(info.range.bottom == Window::at(40).y);
    CHECK(info.offset == Window::at(40));
    CHECK(verified(w.f.tree));
}

TEST_CASE("a change to the longer content makes a new scene, and records nothing") {
    Window w;
    const PrLayoutScene* before = prLayoutTreeScene(w.f.tree);
    w.place(Window::kBase);
    const PrLayoutScene* same = prLayoutTreeScene(w.f.tree);
    CHECK(same == before);
    prLayoutSceneRelease(same);
    w.place(Window::kBase + 20);
    const PrLayoutScene* after = prLayoutTreeScene(w.f.tree);
    CHECK(after != before);
    CHECK(prLayoutTreeStats(w.f.tree).layersRecorded == 0);
    prLayoutSceneRelease(after);
    prLayoutSceneRelease(before);
    CHECK(verified(w.f.tree));
}

TEST_CASE("a window's scrollbar places its thumb over the longer content") {
    Window w(100, 100);
    prLayoutNodeSetScroll(w.f.tree, w.s, Window::at((Window::kLong - 100) / 2));
    render(w.f.tree, 100, 100);
    // The overlay's thumb is as short as a thumb gets, and halfway along its track.
    PrLayoutScrollbarHit hit{};
    REQUIRE(prLayoutNodeScrollbarHit(w.f.tree, w.s, px(96, 50), &hit));
    CHECK(hit.part == PrLayoutScrollbarPart_Thumb);
    CHECK(hit.thumbCenter == doctest::Approx(50).epsilon(0.02));
    CHECK(hit.perPx > 1'000'000);
}

TEST_CASE("the compositor scrolls a window past what it lays out, and gives its client the movement in the longer content") {
    Window w;
    prLayoutNodeSetScroll(w.f.tree, w.s, Window::at(Window::kBase));
    Host host;
    PrLayoutCompositorDesc desc{.context = &host, .clock = &host.clock, .present = hostPresent, .target = hostTarget};
    PrLayoutCompositor* compositor = prLayoutCompositorCreate(&desc);
    const PrLayoutScene* scene = prLayoutTreeScene(w.f.tree);
    commitTree(compositor, w.f.tree, scene, 0, 0);
    prLayoutSceneRelease(scene);
    // What is laid out reaches 40px past the base. The compositor goes on past it, over the longer content.
    for (uint32_t i = 0; i < 3; ++i) {
        CHECK(prLayoutCompositorScrollAt(compositor, 0, px(5, 5), px(0, 30), PrLayoutWheelPhase_Unknown, false,
            prClockNow(&host.clock)));
    }
    Array<PrLayoutScroll> taken;
    PrLayoutScrollFn record = [](void* PR_NULLABLE context, const PrLayoutScroll* scroll) {
        static_cast<Array<PrLayoutScroll>*>(context)->push(*scroll);
    };
    prLayoutCompositorTakeScrolls(compositor, &kPresented, 1, record, &taken);
    REQUIRE(taken.count() == 1);
    CHECK(taken[0].node == w.s);
    CHECK(taken[0].delta == Window::at(90));
    prLayoutCompositorDestroy(compositor);
}

TEST_CASE("scroll anchoring passes over a window, and an erased window leaves nothing behind") {
    // The window is at the start of the longer content, where anchoring could move it.
    Window w;
    w.place(0);
    prLayoutNodeSetScroll(w.f.tree, w.s, Window::at(20));
    w.f.layout(px(20, 40));
    prLayoutNodeSetStyle(w.f.tree, w.blocks[0], w.f.style(block(30)));
    w.f.layout(px(20, 40));
    CHECK(prLayoutNodeScroll(w.f.tree, w.s) == Window::at(20));
    CHECK(w.f.bounds(w.blocks[1]).top == 10);
    PrLayoutScrollAdjustment adjustment{};
    CHECK(prLayoutTreeTakeScrollAdjustments(w.f.tree, &adjustment, 1) == 0);

    prLayoutTreeErase(w.f.tree, w.s);
    PrLayoutBoxStyle scroller = block(40);
    scroller.overflowY = PrLayoutOverflow_Scroll;
    PrLayoutNode again = w.f.element(prLayoutTreeRoot(w.f.tree), scroller);
    w.f.element(again, block(60));
    w.f.layout(px(20, 40));
    PrLayoutScrollInfo info{};
    REQUIRE(prLayoutNodeScrollInfo(w.f.tree, again, &info));
    CHECK(info.range.bottom == Window::at(20).y);
    CHECK(prLayoutNodeScroll(w.f.tree, again) == PrLayoutScrollVec{});
    CHECK(verified(w.f.tree));
}

TEST_CASE("overscroll behavior applies along each scrollable axis of a scroll container, whether or not a user scrolls it") {
    // A box that clips its overflow, which a user cannot scroll, and a box that scrolls in one axis and clips the
    // other, which is not scrollable (css-overflow-3/#overflow-control).
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle hidden = block(10);
    hidden.overflowX = PrLayoutOverflow_Hidden;
    hidden.overflowY = PrLayoutOverflow_Hidden;
    hidden.overscrollY = PrLayoutOverscroll_None;
    PrLayoutNode h = f.element(root, hidden);
    PrLayoutBoxStyle single = block(10);
    single.overflowX = PrLayoutOverflow_Scroll;
    single.overflowY = PrLayoutOverflow_Clip;
    single.overscrollX = PrLayoutOverscroll_Contain;
    single.overscrollY = PrLayoutOverscroll_Contain;
    PrLayoutNode s = f.element(root, single);
    f.element(s, block(30));
    f.layout(px(20, 20));
    PrLayoutScrollInfo info{};
    REQUIRE(prLayoutNodeScrollInfo(f.tree, h, &info));
    CHECK(info.userAxes == 0);
    CHECK(info.chainAxes == PrLayoutScrollFlag_X);
    // The axis that clips has no range, though its content overflows it, so nothing scrolls it from its origin.
    REQUIRE(prLayoutNodeScrollInfo(f.tree, s, &info));
    CHECK(info.chainAxes == PrLayoutScrollFlag_Y);
    CHECK(prLayoutUnitToPx(info.content.bottom) == 30);
    CHECK(info.range.top == 0);
    CHECK(info.range.bottom == 0);
}

TEST_CASE("a scroll container keeps room for its scrollbars between its borders and its padding, as wide as set") {
    Fixture f;
    prLayoutTreeSetScrollbarKind(f.tree, PrLayoutScrollbarKind_Room);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle padded = scroller(PrLayoutOverflow_Scroll);
    for (PrLayoutLength& padding : padded.padding)
        padding = prLayoutLengthPx(10);
    padded.border[PrRectSide_Left] = prLayoutUnitFromPx(2);
    PrLayoutNode a = f.element(root, padded);
    PrLayoutNode inside = f.element(a, block(30));
    PrLayoutBoxStyle thin = scroller(PrLayoutOverflow_Scroll);
    thin.scrollbarWidth = PrLayoutScrollbarWidth_Thin;
    PrLayoutNode b = f.element(root, thin);
    PrLayoutBoxStyle none = scroller(PrLayoutOverflow_Scroll);
    none.scrollbarWidth = PrLayoutScrollbarWidth_None;
    PrLayoutNode c = f.element(root, none);
    f.layout(px(400, 600));
    // The box keeps the border box that its style gives it, and its content box gives up the room: a vertical scrollbar
    // at the right and a horizontal one at the bottom.
    PrLayoutScrollInfo info = scrollInfo(f, a);
    CHECK(prLayoutVecToPx(info.extent) == PrVec2{222, 120});
    CHECK(prLayoutVecToPx(info.portOffset) == PrVec2{2, 0});
    CHECK(prLayoutVecToPx(info.portExtent) == PrVec2{205, 105});
    CHECK(info.scrollbars == (PrLayoutScrollFlag_X | PrLayoutScrollFlag_Y));
    PrLayoutRect child = prLayoutNodeBounds(f.tree, inside, PrLayoutCoordinates_Layout);
    PrLayoutRect box = prLayoutNodeBounds(f.tree, a, PrLayoutCoordinates_Layout);
    CHECK(prLayoutUnitToPx(child.left - box.left) == 12);
    CHECK(prLayoutUnitToPx(child.right - child.left) == 185);
    CHECK(prLayoutVecToPx(scrollInfo(f, b).portExtent) == PrVec2{189, 89});
    info = scrollInfo(f, c);
    CHECK(prLayoutVecToPx(info.portExtent) == PrVec2{200, 100});
    CHECK(info.scrollbars == 0);
    // Scrollbars that take no room still show.
    prLayoutTreeSetScrollbarKind(f.tree, PrLayoutScrollbarKind_None);
    f.layout(px(400, 600));
    info = scrollInfo(f, a);
    CHECK(prLayoutVecToPx(info.portExtent) == PrVec2{220, 120});
    CHECK(info.scrollbars == (PrLayoutScrollFlag_X | PrLayoutScrollFlag_Y));
    CHECK(verified(f.tree));
}

TEST_CASE("an auto scrollbar takes room while its content overflows, and a stable gutter keeps it regardless") {
    Fixture f;
    prLayoutTreeSetScrollbarKind(f.tree, PrLayoutScrollbarKind_Room);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode fits = f.element(root, scroller(PrLayoutOverflow_Auto));
    f.element(fits, block(50));
    PrLayoutNode overflows = f.element(root, scroller(PrLayoutOverflow_Auto));
    f.element(overflows, block(150));
    PrLayoutBoxStyle stable = scroller(PrLayoutOverflow_Hidden);
    stable.scrollbarGutter = PrLayoutScrollbarGutter_Stable;
    PrLayoutNode hidden = f.element(root, stable);
    PrLayoutBoxStyle both = scroller(PrLayoutOverflow_Auto);
    both.scrollbarGutter = PrLayoutScrollbarGutter_StableBothEdges;
    PrLayoutNode edges = f.element(root, both);
    f.layout(px(400, 600));
    CHECK(prLayoutVecToPx(scrollInfo(f, fits).portExtent) == PrVec2{200, 100});
    CHECK(scrollInfo(f, fits).scrollbars == 0);
    CHECK(prLayoutVecToPx(scrollInfo(f, overflows).portExtent) == PrVec2{185, 100});
    CHECK(scrollInfo(f, overflows).scrollbars == PrLayoutScrollFlag_Y);
    // A hidden box shows no scrollbar, and its stable gutter keeps the room of one.
    CHECK(prLayoutVecToPx(scrollInfo(f, hidden).portExtent) == PrVec2{185, 100});
    CHECK(scrollInfo(f, hidden).scrollbars == 0);
    PrLayoutScrollInfo info = scrollInfo(f, edges);
    CHECK(prLayoutVecToPx(info.portOffset) == PrVec2{15, 0});
    CHECK(prLayoutVecToPx(info.portExtent) == PrVec2{170, 100});
    CHECK(verified(f.tree));
}

TEST_CASE("a scroll container's size from its content adds the room of its scrollbars, and one from its style holds it") {
    Fixture f;
    prLayoutTreeSetScrollbarKind(f.tree, PrLayoutScrollbarKind_Room);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    // A box that shrinks to fit grows by the scrollbar that its content turns out to need.
    PrLayoutBoxStyle shrinks = block(20);
    shrinks.width = prLayoutLengthFitContent();
    shrinks.overflowX = PrLayoutOverflow_Auto;
    shrinks.overflowY = PrLayoutOverflow_Auto;
    PrLayoutNode a = f.element(root, shrinks);
    PrLayoutBoxStyle content = block(30);
    content.width = prLayoutLengthPx(100);
    f.element(a, content);
    // An automatic height grows by a horizontal scrollbar, and a minimum height holds it.
    PrLayoutBoxStyle tall = block();
    tall.width = prLayoutLengthPx(200);
    tall.overflowX = PrLayoutOverflow_Scroll;
    tall.overflowY = PrLayoutOverflow_Hidden;
    PrLayoutNode b = f.element(root, tall);
    f.element(b, block(30));
    PrLayoutBoxStyle least = tall;
    least.minHeight = prLayoutLengthPx(50);
    PrLayoutNode c = f.element(root, least);
    f.layout(px(400, 600));
    PrLayoutScrollInfo info = scrollInfo(f, a);
    CHECK(prLayoutVecToPx(info.extent) == PrVec2{115, 20});
    CHECK(prLayoutVecToPx(info.portExtent) == PrVec2{100, 20});
    CHECK(info.scrollbars == PrLayoutScrollFlag_Y);
    CHECK(prLayoutVecToPx(scrollInfo(f, b).extent) == PrVec2{200, 45});
    CHECK(prLayoutVecToPx(scrollInfo(f, c).extent) == PrVec2{200, 50});
    CHECK(prLayoutVecToPx(scrollInfo(f, c).portExtent) == PrVec2{200, 35});
    CHECK(verified(f.tree));
    // The next layout starts from the scrollbars that the last one settled.
    f.layout(px(400, 601));
    CHECK(prLayoutVecToPx(scrollInfo(f, a).extent) == PrVec2{115, 20});
    CHECK(verified(f.tree));
}

TEST_CASE("a scroll container whose scrollbar goes in a later layout measures its content again without the room") {
    // A box that shrinks to fit shows a vertical scrollbar while its content overflows it, and its width adds the room.
    // Layouts that lay out nothing come between, and then the content comes to fit, in a layout that lays the box out
    // once. That layout gives up the scrollbar, and the box's width gives up its room.
    Fixture f;
    prLayoutTreeSetScrollbarKind(f.tree, PrLayoutScrollbarKind_Room);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle shrinks = block(20);
    shrinks.width = prLayoutLengthFitContent();
    shrinks.overflowY = PrLayoutOverflow_Auto;
    PrLayoutNode a = f.element(root, shrinks);
    PrLayoutBoxStyle content = block(30);
    content.width = prLayoutLengthPx(100);
    PrLayoutNode inside = f.element(a, content);
    f.layout(px(400, 600));
    CHECK(prLayoutVecToPx(scrollInfo(f, a).extent) == PrVec2{115, 20});
    CHECK(verified(f.tree));
    for (uint32_t idle = 0; idle < 3; ++idle) {
        f.layout(px(400, 600));
        content.height = prLayoutLengthPx(10);
        prLayoutNodeSetStyle(f.tree, inside, f.style(content));
        f.layout(px(400, 600));
        CHECK(prLayoutVecToPx(scrollInfo(f, a).extent) == PrVec2{100, 20});
        CHECK(verified(f.tree));
        content.height = prLayoutLengthPx(30);
        prLayoutNodeSetStyle(f.tree, inside, f.style(content));
        f.layout(px(400, 600));
        CHECK(prLayoutVecToPx(scrollInfo(f, a).extent) == PrVec2{115, 20});
        CHECK(verified(f.tree));
    }
}

TEST_CASE("a scroll container whose content comes to fit it exactly gives up the scrollbars it had") {
    Fixture f;
    prLayoutTreeSetScrollbarKind(f.tree, PrLayoutScrollbarKind_Room);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle shrinks = block(200);
    shrinks.position = PrLayoutPosition_Absolute;
    shrinks.maxWidth = prLayoutLengthPx(200);
    shrinks.overflowX = PrLayoutOverflow_Auto;
    shrinks.overflowY = PrLayoutOverflow_Auto;
    PrLayoutNode a = f.element(root, shrinks);
    // Content as wide as the box shows a vertical scrollbar, whose room then makes it overflow across too.
    PrLayoutBoxStyle content = block(300);
    content.width = prLayoutLengthPx(150);
    PrLayoutNode inside = f.element(a, content);
    f.layout(px(400, 600));
    CHECK(scrollInfo(f, a).scrollbars == PrLayoutScrollFlag_Y);
    content.width = prLayoutLengthPx(200);
    content.height = prLayoutLengthPx(200);
    prLayoutNodeSetStyle(f.tree, inside, f.style(content, nullptr));
    f.layout(px(400, 600));
    PrLayoutScrollInfo info = scrollInfo(f, a);
    CHECK(prLayoutVecToPx(info.extent) == PrVec2{200, 200});
    CHECK(prLayoutVecToPx(info.portExtent) == PrVec2{200, 200});
    CHECK(info.scrollbars == 0);
    CHECK(verified(f.tree));
}

TEST_CASE("the viewport keeps room for the scrollbars of the root's overflow, and the root lays out in the rest") {
    Fixture f;
    prLayoutTreeSetScrollbarKind(f.tree, PrLayoutScrollbarKind_Room);
    PrLayoutBoxStyle page = block();
    PrLayoutNode root = f.element(kPrLayoutNodeNone, page);
    f.element(root, block(1000));
    f.layout(px(200, 100));
    PrLayoutScrollInfo info = scrollInfo(f, kPrLayoutNodeNone);
    CHECK(prLayoutVecToPx(info.extent) == PrVec2{200, 100});
    CHECK(prLayoutVecToPx(info.portExtent) == PrVec2{185, 100});
    CHECK(info.scrollbars == PrLayoutScrollFlag_Y);
    CHECK(prLayoutScrollRangeToPx(info.range).bottom == 900);
    CHECK(width(prLayoutNodeBounds(f.tree, root, PrLayoutCoordinates_Layout)) == 185);
    CHECK(verified(f.tree));
    // A viewport that shows no scrollbars lays the root out in all of it.
    prLayoutTreeSetViewportScrollbars(f.tree, false);
    f.layout(px(200, 100));
    CHECK(prLayoutVecToPx(scrollInfo(f, kPrLayoutNodeNone).portExtent) == PrVec2{200, 100});
    CHECK(width(prLayoutNodeBounds(f.tree, root, PrLayoutCoordinates_Layout)) == 200);
    prLayoutTreeSetViewportScrollbars(f.tree, true);
    // A root that hides its overflow shows the viewport no scrollbar.
    page.overflowY = PrLayoutOverflow_Hidden;
    prLayoutNodeSetStyle(f.tree, root, f.style(page, nullptr));
    f.layout(px(200, 100));
    CHECK(prLayoutVecToPx(scrollInfo(f, kPrLayoutNodeNone).portExtent) == PrVec2{200, 100});
    CHECK(verified(f.tree));
}

TEST_CASE("a compositor wants a frame when a scrolled container's scrollbar fades, and none once it has faded") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle scroller = block(10);
    scroller.overflowY = PrLayoutOverflow_Scroll;
    PrLayoutNode s = f.element(root, scroller);
    f.element(s, block(10));
    f.element(s, block(10));
    prLayoutTreeSetScrollbarKind(f.tree, PrLayoutScrollbarKind_Overlay);
    prLayoutTreeSetScrollbarsWhileActive(f.tree, true);
    f.layout(px(20, 20));
    Host host;
    PrLayoutCompositorDesc desc{.context = &host, .clock = &host.clock, .present = hostPresent, .target = hostTarget};
    PrLayoutCompositor* compositor = prLayoutCompositorCreate(&desc);
    const PrLayoutScene* scene = prLayoutTreeScene(f.tree);
    commitTree(compositor, f.tree, scene, 0, 0);
    prLayoutSceneRelease(scene);
    prLayoutCompositorFrame(compositor);
    CHECK(prLayoutCompositorScrollAt(compositor, 0, px(5, 5), px(0, 5), PrLayoutWheelPhase_Unknown, false,
        prClockNow(&host.clock)));
    prLayoutCompositorFrame(compositor);
    CHECK_FALSE(prLayoutCompositorWantsFrame(compositor));
    // The scroll shows the scrollbar, which fades at the time that the compositor names, and from then a frame is
    // wanted until it has faded.
    CHECK(prLayoutCompositorScrollbarShows(compositor, 0, s));
    PrClockTime fade = prLayoutCompositorFrameTime(compositor);
    REQUIRE_FALSE(prClockTimeIsNone(fade));
    host.now = fade - host.clock.at(0);
    CHECK(prLayoutCompositorWantsFrame(compositor));
    for (uint32_t i = 0; i < 100 && !prClockTimeIsNone(prLayoutCompositorFrameTime(compositor)); ++i) {
        double at = prLayoutCompositorFrameTime(compositor) - host.clock.at(0);
        host.now = at > host.now + 16 ? at : host.now + 16;
        prLayoutCompositorFrame(compositor);
    }
    CHECK(prClockTimeIsNone(prLayoutCompositorFrameTime(compositor)));
    CHECK_FALSE(prLayoutCompositorWantsFrame(compositor));
    prLayoutCompositorDestroy(compositor);
}

TEST_CASE("a compositor scrolls what a user scrolls, and hands the offsets back") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle scroller = block(10);
    scroller.overflowY = PrLayoutOverflow_Scroll;
    PrLayoutNode s = f.element(root, scroller);
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    f.element(s, block(10), &red);
    f.element(s, block(10), &green);
    f.element(root, block(40));
    f.layout(px(20, 20));
    Host host;
    PrLayoutCompositorDesc desc{
        .context = &host,
        .clock = &host.clock,
        .present = hostPresent,
        .target = hostTarget,
        .wantFrame = hostWantFrame,
    };
    PrLayoutCompositor* compositor = prLayoutCompositorCreate(&desc);
    auto commit = [&](uint32_t applied) {
        const PrLayoutScene* scene = prLayoutTreeScene(f.tree);
        commitTree(compositor, f.tree, scene, 0, applied);
        prLayoutSceneRelease(scene);
    };
    commit(0);
    // The host hears once that a frame is wanted, however much changes before the frame.
    CHECK(host.wanted == 1);
    commit(0);
    CHECK(host.wanted == 1);
    prLayoutCompositorFrame(compositor);
    CHECK(pixel(host.pixels, 20, 5, 5) == "255 0 0 255");
    CHECK_FALSE(prLayoutCompositorWantsFrame(compositor));

    // A pointer that stays off the scrollbars wants no frame, and one that reaches or leaves them does.
    prLayoutCompositorNoteScrollbarPointer(compositor, 0, kPrLayoutNodeNone, 0, 0, 0);
    CHECK_FALSE(prLayoutCompositorWantsFrame(compositor));
    prLayoutCompositorNoteScrollbarPointer(compositor, 0, s, PrLayoutScrollFlag_Y, 0, 0);
    CHECK(prLayoutCompositorWantsFrame(compositor));
    prLayoutCompositorFrame(compositor);
    prLayoutCompositorNoteScrollbarPointer(compositor, 0, s, PrLayoutScrollFlag_Y, 0, 0);
    CHECK_FALSE(prLayoutCompositorWantsFrame(compositor));
    prLayoutCompositorNoteScrollbarPointer(compositor, 0, kPrLayoutNodeNone, 0, 0, 0);
    CHECK(prLayoutCompositorWantsFrame(compositor));
    prLayoutCompositorFrame(compositor);
    CHECK(host.wanted == 3);

    // The wheel over the container scrolls it, and past its range, scrolls the viewport around it. The scroll wants a
    // frame to show it, and a scroll that moves nothing does not.
    CHECK_FALSE(prLayoutCompositorScrollAt(compositor, 0, px(5, 5), px(0, -15), PrLayoutWheelPhase_Unknown, false,
        prClockNow(&host.clock)));
    CHECK(host.wanted == 3);
    CHECK(prLayoutCompositorScrollAt(compositor, 0, px(5, 5), px(0, 15), PrLayoutWheelPhase_Unknown, false,
        prClockNow(&host.clock)));
    CHECK(prLayoutCompositorWantsFrame(compositor));
    CHECK(host.wanted == 4);
    prLayoutCompositorFrame(compositor);
    CHECK_FALSE(prLayoutCompositorWantsFrame(compositor));
    CHECK(pixel(host.pixels, 20, 5, 5) == "0 0 0 0");
    CHECK(prLayoutCompositorStats(compositor).scrolled == 2);
    // The scroll that moved nothing is not a change of the offsets.
    CHECK(prLayoutCompositorStats(compositor).scrolls == 1);
    // A commit of offsets read before the client applied the compositor's offsets undoes none of them.
    commit(0);
    prLayoutCompositorFrame(compositor);
    CHECK(pixel(host.pixels, 20, 5, 0) == "0 255 0 255");
    CHECK(prLayoutCompositorStats(compositor).scrolled == 2);
    struct Taken {
        PrLayoutTree* tree;
        uint32_t count;
    } taken{f.tree, 0};
    PrLayoutScrollFn apply = [](void* PR_NULLABLE context, const PrLayoutScroll* scroll) {
        Taken* t = static_cast<Taken*>(context);
        addScroll(t->tree, scroll);
        ++t->count;
    };
    uint32_t applied = prLayoutCompositorTakeScrolls(compositor, &kPresented, 1, apply, &taken);
    CHECK(taken.count == 2);
    CHECK(scrollOf(f.tree, s).y == 10.0f);
    CHECK(scrollOf(f.tree, kPrLayoutNodeNone).y == 5.0f);

    // A commit after the client applied them gives the client's offsets, which are the same.
    commit(applied);
    prLayoutCompositorFrame(compositor);
    CHECK(prLayoutCompositorStats(compositor).scrolled == 0);
    CHECK(pixel(host.pixels, 20, 5, 0) == "0 255 0 255");

    // The client's own scroll shows with its next commit, of the same scene: the container is back at the top. It is a
    // change of what the commit shows, and no scroll of the compositor's.
    prLayoutNodeSetScroll(f.tree, s, scrollPx(0, 0));
    uint32_t commits = prLayoutCompositorStats(compositor).commits;
    commit(applied);
    prLayoutCompositorFrame(compositor);
    CHECK(pixel(host.pixels, 20, 5, 0) == "255 0 0 255");
    CHECK(prLayoutCompositorStats(compositor).commits == commits + 1);
    CHECK(prLayoutCompositorStats(compositor).scrolls == 1);
    prLayoutCompositorDestroy(compositor);
}

TEST_CASE("content far down a document paints, places and hits as it does at the top") {
    // A box with text a quarter pixel below `spacer`, and room below it, with the viewport scrolled to the spacer's
    // end.
    struct Page {
        Fixture f;
        PrLayoutNode content = kPrLayoutNodeNone;
        explicit Page(float spacer) {
            PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
            f.element(root, block(spacer));
            PrLayoutBoxStyle box = block();
            setMargins(box, 0.25f, 0);
            PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
            content = f.element(root, box, &green);
            f.text(content, "Ag");
            f.element(root, block(40));
            f.layout(px(40, 40));
            prLayoutNodeSetScroll(f.tree, kPrLayoutNodeNone, scrollPx(0, spacer));
        }
    };
    Page top(0);
    Page far(8000000);
    checkRect(far.f.bounds(far.content), 0, 0.25, 40, double(top.f.bounds(top.content).bottom));
    CHECK(far.f.hit(PrVec2{30, 1}) == far.content);
    CHECK(render(far.f.tree, 40, 40) == render(top.f.tree, 40, 40));
}

TEST_CASE("a compositor shows an embedded scene in its slot, and scrolls into it before the scene around it") {
    Fixture f;
    PrLayoutDecorationStyle blue = background(PrColor{0, 0, 1, 1});
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    f.element(root, block(4), &blue);
    PrLayoutBoxStyle slotBox = block();
    slotBox.width = prLayoutLengthPx(20);
    slotBox.height = prLayoutLengthPx(10);
    PrLayoutNode slot = replaced(f, root, slotBox, prLayoutNaturalSizeNone());
    PrLayoutContent embedded{};
    embedded.kind = PrLayoutContentKind_Embed;
    embedded.embed = 7;
    prLayoutNodeSetContent(f.tree, slot, &embedded);
    f.element(root, block(20));
    f.layout(px(20, 20));
    const PrLayoutScene* outer = prLayoutTreeScene(f.tree);
    PrLayoutSceneEmbed embeds[2] = {};
    REQUIRE(prLayoutSceneEmbeds(outer, embeds, 2) == 1);
    CHECK(embeds[0].embed == 7);
    CHECK(embeds[0].node == slot);
    CHECK(embeds[0].extent == px(20, 10));

    // The embedded document: red over green, twice as tall as its slot.
    Fixture document;
    PrLayoutTree* inner = document.tree;
    PrLayoutNode innerRoot = prLayoutNodeCreateElement(inner, kPrLayoutNodeNone, document.style(block()));
    PrLayoutDecorationStyle redFill = background(PrColor{1, 0, 0, 1});
    PrLayoutDecorationStyle greenFill = background(PrColor{0, 1, 0, 1});
    prLayoutNodeCreateElement(inner, innerRoot, document.style(block(10), &redFill));
    prLayoutNodeCreateElement(inner, innerRoot, document.style(block(10), &greenFill));
    PrLayoutViewport innerViewport{.root = innerRoot, .extent = px(20, 10)};
    prLayoutTreeLayout(inner, &innerViewport, nullptr, 0);
    const PrLayoutScene* innerScene = prLayoutTreeScene(inner);

    Host host;
    PrLayoutCompositorDesc desc{.context = &host, .clock = &host.clock, .present = hostPresent, .target = hostTarget};
    PrLayoutCompositor* compositor = prLayoutCompositorCreate(&desc);
    commitTree(compositor, f.tree, outer, 0, 0);
    commitTree(compositor, inner, innerScene, 7, 0);
    prLayoutCompositorFrame(compositor);
    CHECK(pixel(host.pixels, 20, 5, 2) == "0 0 255 255");
    CHECK(pixel(host.pixels, 20, 5, 8) == "255 0 0 255");

    // A scroll over the slot scrolls the embedded document, and what it cannot take scrolls the document around it.
    CHECK(prLayoutCompositorScrollAt(compositor, 0, px(5, 8), px(0, 10), PrLayoutWheelPhase_Unknown, false,
        prClockNow(&host.clock)));
    prLayoutCompositorFrame(compositor);
    CHECK(pixel(host.pixels, 20, 5, 8) == "0 255 0 255");
    // A later gesture, after a pause, chains past the embedded document at its end.
    host.now += kPrLayoutWheelSequenceGap + 1;
    CHECK(prLayoutCompositorScrollAt(compositor, 0, px(5, 8), px(0, 4), PrLayoutWheelPhase_Unknown, false,
        prClockNow(&host.clock)));
    struct Taken {
        PrLayoutScrollVec outer;
        PrLayoutScrollVec inner;
    } taken{};
    // Each client takes the offsets of its own contents.
    const uint64_t both[] = {0, 7};
    prLayoutCompositorTakeScrolls(compositor, &both[1], 1, [](void* PR_NULLABLE context, const PrLayoutScroll* scroll) {
        static_cast<Taken*>(context)->inner = scroll->delta;
    }, &taken);
    CHECK(taken.inner == scrollPx(0, 10));
    CHECK(taken.outer == scrollPx(0, 0));
    prLayoutCompositorTakeScrolls(compositor, both, 2, [](void* PR_NULLABLE context, const PrLayoutScroll* scroll) {
        Taken* t = static_cast<Taken*>(context);
        (scroll->embed == 7 ? t->inner : t->outer) = scroll->delta;
    }, &taken);
    CHECK(taken.outer == scrollPx(0, 4));

    // A slot whose content is dropped shows nothing.
    removeContent(compositor, 7);
    prLayoutCompositorFrame(compositor);
    CHECK(pixel(host.pixels, 20, 5, 5) == "0 0 0 0");
    prLayoutCompositorDestroy(compositor);
    prLayoutSceneRelease(outer);
    prLayoutSceneRelease(innerScene);
}

TEST_CASE("a commit is one frame of the client: its scenes and its removals show together") {
    // A slot of the presented scene that embeds 7, red in its first scene and green in its second.
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle slotBox = block();
    slotBox.width = prLayoutLengthPx(20);
    slotBox.height = prLayoutLengthPx(10);
    PrLayoutNode slot = replaced(f, root, slotBox, prLayoutNaturalSizeNone());
    PrLayoutContent embedded{};
    embedded.kind = PrLayoutContentKind_Embed;
    embedded.embed = 7;
    prLayoutNodeSetContent(f.tree, slot, &embedded);
    f.layout(px(20, 10));
    const PrLayoutScene* outer = prLayoutTreeScene(f.tree);
    Fixture document;
    PrLayoutTree* inner = document.tree;
    PrLayoutNode innerRoot = prLayoutNodeCreateElement(inner, kPrLayoutNodeNone, document.style(block()));
    PrLayoutDecorationStyle redFill = background(PrColor{1, 0, 0, 1});
    PrLayoutNode box = prLayoutNodeCreateElement(inner, innerRoot, document.style(block(10), &redFill));
    PrLayoutViewport innerViewport{.root = innerRoot, .extent = px(20, 10)};
    prLayoutTreeLayout(inner, &innerViewport, nullptr, 0);
    const PrLayoutScene* red = prLayoutTreeScene(inner);
    PrLayoutDecorationStyle greenFill = background(PrColor{0, 1, 0, 1});
    prLayoutNodeSetStyle(inner, box, document.style(block(10), &greenFill));
    prLayoutTreeLayout(inner, &innerViewport, nullptr, 0);
    const PrLayoutScene* green = prLayoutTreeScene(inner);

    Host host;
    PrLayoutCompositorDesc desc{
        .context = &host,
        .clock = &host.clock,
        .present = hostPresent,
        .target = hostTarget,
        .wantFrame = hostWantFrame,
    };
    PrLayoutCompositor* compositor = prLayoutCompositorCreate(&desc);
    PrLayoutCommitScene scenes[2] = {
        {.embed = 0, .scene = outer, .transform = prAffine2Identity()},
        {.embed = 7, .scene = red, .transform = prAffine2Identity()},
    };
    PrLayoutCommit commit{.scenes = scenes, .sceneCount = 2};
    prLayoutCompositorCommit(compositor, &commit);
    CHECK(host.wanted == 1);
    prLayoutCompositorFrame(compositor);
    CHECK(pixel(host.pixels, 20, 5, 5) == "255 0 0 255");
    CHECK(prLayoutCompositorStats(compositor).commits == 2);

    // A commit that changes only the embedded content changes one scene, and the presented scene, the same as the last
    // commit's, is no change.
    scenes[1].scene = green;
    prLayoutCompositorCommit(compositor, &commit);
    CHECK(prLayoutCompositorStats(compositor).commits == 3);
    prLayoutCompositorFrame(compositor);
    CHECK(pixel(host.pixels, 20, 5, 5) == "0 255 0 255");

    // A commit that drops the content leaves its slot empty in the frame that shows the commit's presented scene.
    uint64_t dropped = 7;
    PrLayoutCommit drop{.scenes = scenes, .sceneCount = 1, .removed = &dropped, .removedCount = 1};
    prLayoutCompositorCommit(compositor, &drop);
    CHECK(prLayoutCompositorWantsFrame(compositor));
    CHECK(prLayoutCompositorStats(compositor).removals == 1);
    prLayoutCompositorFrame(compositor);
    CHECK(pixel(host.pixels, 20, 5, 5) == "0 0 0 0");
    prLayoutCompositorDestroy(compositor);
    prLayoutSceneRelease(outer);
    prLayoutSceneRelease(red);
    prLayoutSceneRelease(green);
}

TEST_CASE("a compositor says whether it holds scrolls that a client has not taken") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    f.element(root, block(40));
    f.layout(px(20, 20));
    Host host;
    PrLayoutCompositorDesc desc{.context = &host, .clock = &host.clock, .present = hostPresent, .target = hostTarget};
    PrLayoutCompositor* compositor = prLayoutCompositorCreate(&desc);
    const PrLayoutScene* scene = prLayoutTreeScene(f.tree);
    commitTree(compositor, f.tree, scene, 0, 0);
    prLayoutSceneRelease(scene);
    const uint64_t other = 3;
    CHECK_FALSE(prLayoutCompositorHasScrolls(compositor, &kPresented, 1));
    CHECK(prLayoutCompositorScrollAt(compositor, 0, px(5, 5), px(0, 5), PrLayoutWheelPhase_Unknown, false,
        prClockNow(&host.clock)));
    CHECK(prLayoutCompositorHasScrolls(compositor, &kPresented, 1));
    // Another client's contents hold none.
    CHECK_FALSE(prLayoutCompositorHasScrolls(compositor, &other, 1));
    PrLayoutScrollFn ignore = [](void* PR_NULLABLE, const PrLayoutScroll*) {};
    prLayoutCompositorTakeScrolls(compositor, &kPresented, 1, ignore, nullptr);
    CHECK_FALSE(prLayoutCompositorHasScrolls(compositor, &kPresented, 1));
    prLayoutCompositorDestroy(compositor);
}

TEST_CASE("a compositor wants frames for the contents that its presented scene shows, and for no others") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle slotBox = block();
    slotBox.width = prLayoutLengthPx(20);
    slotBox.height = prLayoutLengthPx(10);
    PrLayoutNode slot = replaced(f, root, slotBox, prLayoutNaturalSizeNone());
    PrLayoutContent embedded{};
    embedded.kind = PrLayoutContentKind_Embed;
    embedded.embed = 7;
    prLayoutNodeSetContent(f.tree, slot, &embedded);
    f.layout(px(20, 10));
    const PrLayoutScene* outer = prLayoutTreeScene(f.tree);

    // Two documents, as of two tabs, of which the slot shows the first.
    Fixture document;
    PrLayoutTree* inner = document.tree;
    PrLayoutNode innerRoot = prLayoutNodeCreateElement(inner, kPrLayoutNodeNone, document.style(block()));
    PrLayoutDecorationStyle redFill = background(PrColor{1, 0, 0, 1});
    PrLayoutNode red = prLayoutNodeCreateElement(inner, innerRoot, document.style(block(10), &redFill));
    PrLayoutViewport innerViewport{.root = innerRoot, .extent = px(20, 10)};
    prLayoutTreeLayout(inner, &innerViewport, nullptr, 0);
    const PrLayoutScene* first = prLayoutTreeScene(inner);
    PrLayoutDecorationStyle greenFill = background(PrColor{0, 1, 0, 1});
    prLayoutNodeSetStyle(inner, red, document.style(block(10), &greenFill));
    prLayoutTreeLayout(inner, &innerViewport, nullptr, 0);
    const PrLayoutScene* second = prLayoutTreeScene(inner);

    Host host;
    PrLayoutCompositorDesc desc{
        .context = &host,
        .clock = &host.clock,
        .present = hostPresent,
        .target = hostTarget,
        .wantFrame = hostWantFrame,
    };
    PrLayoutCompositor* compositor = prLayoutCompositorCreate(&desc);
    commitTree(compositor, f.tree, outer, 0, 0);
    commitTree(compositor, inner, first, 7, 0);
    prLayoutCompositorFrame(compositor);
    CHECK(pixel(host.pixels, 20, 5, 5) == "255 0 0 255");
    CHECK_FALSE(prLayoutCompositorWantsFrame(compositor));
    uint32_t wanted = host.wanted;

    // A commit for a content that no slot shows wants no frame.
    commitTree(compositor, inner, second, 9, 0);
    CHECK_FALSE(prLayoutCompositorWantsFrame(compositor));
    CHECK(host.wanted == wanted);

    // The slot shows the other content once the presented scene embeds it, and the first content's changes want no
    // frame from then on.
    embedded.embed = 9;
    prLayoutNodeSetContent(f.tree, slot, &embedded);
    f.layout(px(20, 10));
    const PrLayoutScene* moved = prLayoutTreeScene(f.tree);
    commitTree(compositor, f.tree, moved, 0, 0);
    CHECK(prLayoutCompositorWantsFrame(compositor));
    prLayoutCompositorFrame(compositor);
    CHECK(pixel(host.pixels, 20, 5, 5) == "0 255 0 255");
    commitTree(compositor, inner, second, 7, 0);
    CHECK_FALSE(prLayoutCompositorWantsFrame(compositor));

    // Dropping a content that no frame shows wants no frame either, and dropping the shown one does.
    removeContent(compositor, 7);
    CHECK_FALSE(prLayoutCompositorWantsFrame(compositor));
    removeContent(compositor, 9);
    CHECK(prLayoutCompositorWantsFrame(compositor));
    prLayoutCompositorDestroy(compositor);
    prLayoutSceneRelease(outer);
    prLayoutSceneRelease(moved);
    prLayoutSceneRelease(first);
    prLayoutSceneRelease(second);
}

TEST_CASE("a font set change that changes no answer shapes and lays out nothing") {
    Fixture f;
    // Two rules of one source, which share its font.
    const PrFont* cousine = fontFile("Cousine-Regular.ttf");
    addWeb(f, 1, cousine);
    addWeb(f, 2, cousine);
    prFontRelease(cousine);
    WebAndDefault nodes = webAndDefault(f);
    f.layout(px(400, 400));
    float width = prRectWidth(f.bounds(nodes.web));
    // The serving rule is removed, and the other stays: the same font sets the text.
    prFontSetRemove(f.fonts, 2);
    f.layout(px(400, 400));
    CHECK(prLayoutTreeStats(f.tree).inlinesShaped == 0);
    CHECK(prLayoutTreeStats(f.tree).blocksLaidOut == 0);
    CHECK(prRectWidth(f.bounds(nodes.web)) == width);
    CHECK(verified(f.tree));
}

TEST_CASE("a change of a text font's answers shapes and lays out the text its groups set, and nothing else") {
    Fixture f;
    const PrFont* cousine = fontFile("Cousine-Regular.ttf");
    const PrFont* tinos = fontFile("Tinos-Regular.ttf");
    addWeb(f, 1, cousine);
    webAndDefault(f);
    f.layout(px(400, 400));
    // A face of the family added after the first, which serves the text first. Both groups of the text font change,
    // though they share it, and the block of the default family keeps its shaping.
    addWeb(f, 2, tinos);
    f.layout(px(400, 400));
    CHECK(prLayoutTreeStats(f.tree).inlinesShaped == 2);
    CHECK(verified(f.tree));
    prFontRelease(tinos);
    prFontRelease(cousine);
}

TEST_CASE("positioned boxes after the first that share a scroll container are hit where the scroll draws them") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle port = block();
    port.height = prLayoutLengthPx(100);
    port.overflowY = PrLayoutOverflow_Scroll;
    port.overflowX = PrLayoutOverflow_Hidden;
    PrLayoutNode view = f.element(root, port);
    PrLayoutBoxStyle spacer = block();
    spacer.height = prLayoutLengthPx(200);
    f.element(view, spacer);
    PrLayoutBoxStyle card = block();
    card.overflowX = card.overflowY = PrLayoutOverflow_Clip;
    PrLayoutNode clip = f.element(view, card);
    PrLayoutBoxStyle rowStyle = block();
    rowStyle.display = PrLayoutDisplay_Flex;
    rowStyle.height = prLayoutLengthPx(20);
    PrLayoutNode row = f.element(clip, rowStyle);
    PrLayoutBoxStyle name = block();
    name.width = prLayoutLengthPx(50);
    f.element(row, name);
    PrLayoutBoxStyle lane = block();
    lane.position = PrLayoutPosition_Relative;
    lane.overflowX = lane.overflowY = PrLayoutOverflow_Clip;
    PrLayoutFlexStyle grow = prLayoutFlexStyleDefault();
    grow.grow = 1;
    grow.basis = prLayoutLengthPx(0);
    PrLayoutNode positioned = f.element(row, lane, nullptr, nullptr, nullptr, &grow);
    // The relative lane and the absolute box in it are listed in the root's stacking context one after the other, and
    // both are under the scroll container.
    PrLayoutBoxStyle spanStyle = block();
    spanStyle.position = PrLayoutPosition_Absolute;
    spanStyle.inset[PrRectSide_Left] = prLayoutLengthPercent(50);
    spanStyle.inset[PrRectSide_Top] = prLayoutLengthPx(3);
    spanStyle.inset[PrRectSide_Bottom] = prLayoutLengthPx(3);
    spanStyle.width = prLayoutLengthPercent(20);
    PrLayoutNode inner = f.element(positioned, spanStyle);
    f.layout(px(400, 300));
    render(f.tree, 400, 300);
    prLayoutNodeSetScroll(f.tree, view, scrollPx(0, 120));
    render(f.tree, 400, 300);
    CHECK(f.hit(PrVec2{100, 90}) == positioned);
    CHECK(f.hit(PrVec2{250, 90}) == inner);
}

TEST_CASE("a box's edges snap to the nearest target pixel of their position, half up, however the box is nested") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutDecorationStyle black = background(PrColor{0, 0, 0, 1});
    f.element(root, placedAt(10.25f, 0, 10, 4), &black);
    f.element(root, placedAt(10.5f, 5, 10, 4), &black);
    // A box at 0.25 in a box at 10.25 is at 10.5, which rounds up, where each offset alone would round down.
    PrLayoutNode outer = f.element(root, placedAt(10.25f, 10, 20, 4));
    f.element(outer, placedAt(0.25f, 0, 10, 4), &black);
    f.layout(px(40, 20));
    Array<uint8_t> pixels = render(f.tree, 40, 20);
    CHECK(verified(f.tree));
    CHECK(pixel(pixels, 40, 9, 1) == kClear);
    CHECK(pixel(pixels, 40, 10, 1) == kBlack);
    CHECK(pixel(pixels, 40, 19, 1) == kBlack);
    CHECK(pixel(pixels, 40, 20, 1) == kClear);
    const uint32_t rows[] = {6u, 11u};
    for (uint32_t y : rows) {
        CHECK(pixel(pixels, 40, 10, y) == kClear);
        CHECK(pixel(pixels, 40, 11, y) == kBlack);
        CHECK(pixel(pixels, 40, 20, y) == kBlack);
        CHECK(pixel(pixels, 40, 21, y) == kClear);
    }
}

TEST_CASE("boxes that abut at a fraction of a pixel meet on one snapped edge, with no seam") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle rowStyle = placedAt(10.5f, 0, 100, 4);
    rowStyle.display = PrLayoutDisplay_Flex;
    PrLayoutNode row = f.element(root, rowStyle);
    PrLayoutFlexStyle grow = prLayoutFlexStyleDefault();
    grow.grow = 1;
    grow.basis = prLayoutLengthPx(0);
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    PrLayoutDecorationStyle blue = background(PrColor{0, 0, 1, 1});
    f.element(row, block(), &red, nullptr, nullptr, &grow);
    f.element(row, block(), &green, nullptr, nullptr, &grow);
    f.element(row, block(), &blue, nullptr, nullptr, &grow);
    f.layout(px(120, 4));
    Array<uint8_t> pixels = render(f.tree, 120, 4);
    // The first item ends at 10.5 + 33.33, which rounds to 44.
    CHECK(pixel(pixels, 120, 10, 1) == kClear);
    CHECK(pixel(pixels, 120, 11, 1) == "255 0 0 255");
    CHECK(pixel(pixels, 120, 43, 1) == "255 0 0 255");
    CHECK(pixel(pixels, 120, 44, 1) == "0 255 0 255");
}

TEST_CASE("at a ratio that is not whole, edges snap to target pixels and borders are whole target pixels") {
    Fixture f;
    prLayoutTreeSetTargetPixelRatio(f.tree, 1.5f);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutDecorationStyle black = background(PrColor{0, 0, 0, 1});
    // 10.25px is 15.375 target pixels, and 20.25px is 30.375.
    f.element(root, placedAt(10.25f, 0, 10, 4), &black);
    // A border's width snaps as a border width: under a target pixel is one, and a wider one is floored.
    PrLayoutBoxStyle bordered = placedAt(10, 10, 20, 6);
    PrLayoutDecorationStyle decoration = background(PrColor{1, 1, 1, 1});
    for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
        bordered.border[side] = prLayoutUnitFromPx(1);
        decoration.borderStyle[side] = PrDrawBorderStyle_Solid;
        decoration.borderColor[side] = prColor16FromColor(PrColor{0, 0, 0, 1});
    }
    PrLayoutNode framed = f.element(root, bordered, &decoration);
    PrLayoutBoxStyle widths = placedAt(0, 20, 10, 4);
    widths.border[PrRectSide_Top] = prLayoutUnitFromPx(0.1f);
    widths.border[PrRectSide_Right] = prLayoutUnitFromPx(1.7f);
    widths.border[PrRectSide_Bottom] = prLayoutUnitFromPx(2);
    PrLayoutNode measured = f.element(root, widths);
    f.layout(px(40, 30));
    Array<uint8_t> pixels = renderAt(f.tree, 60, 45, 1.5f);
    CHECK(verified(f.tree));
    CHECK(pixel(pixels, 60, 14, 1) == kClear);
    CHECK(pixel(pixels, 60, 15, 1) == kBlack);
    CHECK(pixel(pixels, 60, 29, 1) == kBlack);
    CHECK(pixel(pixels, 60, 30, 1) == kClear);
    // The 1px border is one target pixel, 2/3 px, on every side. The border box spans 20px of content and the two
    // borders, so it ends at 31.3125px, 46.97 target pixels, which rounds to 47.
    CHECK(prLayoutNodeBorderWidth(f.tree, framed, PrRectSide_Left) == prLayoutUnitFromPxFloorDouble(1 / 1.5));
    CHECK(pixel(pixels, 60, 15, 20) == kBlack);
    CHECK(pixel(pixels, 60, 16, 20) == "255 255 255 255");
    CHECK(pixel(pixels, 60, 45, 20) == "255 255 255 255");
    CHECK(pixel(pixels, 60, 46, 20) == kBlack);
    CHECK(pixel(pixels, 60, 47, 20) == kClear);
    CHECK(prLayoutNodeBorderWidth(f.tree, measured, PrRectSide_Top) == prLayoutUnitFromPxFloorDouble(1 / 1.5));
    CHECK(prLayoutNodeBorderWidth(f.tree, measured, PrRectSide_Right) == prLayoutUnitFromPxFloorDouble(2 / 1.5));
    CHECK(prLayoutNodeBorderWidth(f.tree, measured, PrRectSide_Bottom) == prLayoutUnitFromPx(2));
    CHECK(prLayoutNodeBorderWidth(f.tree, measured, PrRectSide_Left) == kLayoutUnitZero);
}

TEST_CASE("at a fractional pixel ratio, a 1px border with square or round corners shows on every side at any offset") {
    // A box with a black 1px border around white is placed at each multiple of 1/24 px, and painted at a pixel ratio of
    // 1.5. At every offset, the row of target pixels at the middle of each side is black.
    for (uint32_t round = 0; round < 2; ++round) {
        for (uint32_t step = 0; step < 48; ++step) {
            Fixture f;
            prLayoutTreeSetTargetPixelRatio(f.tree, 1.5f);
            PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
            float offset = 10 + float(step) / 24;
            PrLayoutBoxStyle bordered = placedAt(offset, offset, 20, 12);
            PrLayoutDecorationStyle decoration = background(PrColor{1, 1, 1, 1});
            for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
                bordered.border[side] = prLayoutUnitFromPx(1);
                decoration.borderStyle[side] = PrDrawBorderStyle_Solid;
                decoration.borderColor[side] = prColor16FromColor(PrColor{0, 0, 0, 1});
            }
            for (PrLayoutLength& radius : decoration.radii)
                radius = prLayoutLengthPx(round != 0 ? 4.0f : 0.0f);
            f.element(root, bordered, &decoration);
            f.layout(px(40, 40));
            Array<uint8_t> pixels = renderAt(f.tree, 60, 60, 1.5f);
            CAPTURE(round);
            CAPTURE(offset);
            // The border box is 22px by 14px, with its top left at `offset`. The middle of its top side is 11px across,
            // and the middle of its left side is 7px down. Both are away from the corners.
            uint32_t across = uint32_t((offset + 11) * 1.5f);
            uint32_t down = uint32_t((offset + 7) * 1.5f);
            uint32_t top = 0;
            while (top < 60 && pixel(pixels, 60, across, top) == kClear)
                ++top;
            CHECK(pixel(pixels, 60, across, top) == kBlack);
            uint32_t left = 0;
            while (left < 60 && pixel(pixels, 60, left, down) == kClear)
                ++left;
            CHECK(pixel(pixels, 60, left, down) == kBlack);
        }
    }
}

TEST_CASE("text's baseline lands on a whole target pixel, and its glyphs keep their place along the line") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    f.element(root, block(4.25f));
    PrLayoutBoxStyle indented = block();
    indented.padding[PrRectSide_Left] = prLayoutLengthPx(0.25f);
    PrLayoutNode line = f.element(root, indented);
    f.text(line, "Ab");
    f.layout(px(100, 40));
    Array<DrawnGlyph> drawn = drawnGlyphs(f.tree);
    REQUIRE(drawn.count() == 2);
    CHECK(drawn[0].x == doctest::Approx(0.25));
    for (const DrawnGlyph& glyph : drawn)
        CHECK(glyph.y == doctest::Approx(double(int64_t(glyph.y + 0.5))));
}

TEST_CASE("a recording is reused wherever it moves, and its edges snap where it is played") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    PrLayoutNode spacer = f.element(root, block(1));
    PrLayoutNode section = f.element(root, block());
    for (int i = 0; i < 4; ++i)
        f.element(section, block(1), &red);
    auto paint = [&]() {
        f.layout(px(10, 20));
        Array<uint8_t> pixels = render(f.tree, 10, 20);
        CHECK(verified(f.tree));
        return pixels;
    };
    paint();
    prLayoutNodeSetStyle(f.tree, spacer, f.style(block(3)));
    paint();
    uint32_t whole = prLayoutTreeStats(f.tree).subtreesReused;
    CHECK(whole != 0);
    // A move by a fraction of a pixel reuses as much as a move by whole pixels: snapping happens as the list plays.
    prLayoutNodeSetStyle(f.tree, spacer, f.style(block(3.5f)));
    Array<uint8_t> pixels = paint();
    CHECK(prLayoutTreeStats(f.tree).subtreesReused == whole);
    // The section's first leaf, from 3.5 to 4.5, snaps to the pixel from 4 to 5.
    CHECK(pixel(pixels, 10, 5, 3) == kClear);
    CHECK(pixel(pixels, 10, 5, 4) == "255 0 0 255");
    CHECK(pixel(pixels, 10, 5, 7) == "255 0 0 255");
    CHECK(pixel(pixels, 10, 5, 8) == kClear);
}

TEST_CASE("a scroll offset plays rounded to whole target pixels, and records nothing") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle scroller = block(20);
    scroller.overflowY = PrLayoutOverflow_Scroll;
    PrLayoutNode s = f.element(root, scroller);
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    f.element(s, block(10), &red);
    f.element(s, block(30), &green);
    f.layout(px(10, 20));
    render(f.tree, 10, 20);
    // 2.5 rounds to 3, so the red box covers the pixels above 7 whole.
    prLayoutNodeSetScroll(f.tree, s, scrollPx(0, 2.5f));
    Array<uint8_t> pixels = render(f.tree, 10, 20);
    CHECK(prLayoutTreeStats(f.tree).layersRecorded == 0);
    CHECK(pixel(pixels, 10, 5, 6) == "255 0 0 255");
    CHECK(pixel(pixels, 10, 5, 7) == "0 255 0 255");
    PrLayoutScrollInfo info{};
    REQUIRE(prLayoutNodeScrollInfo(f.tree, s, &info));
    CHECK(info.offset == scrollPx(0, 2.5f));
}

TEST_CASE("replaced content fills its content box's snapped edges") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode image = replaced(f, root, placedAt(10.25f, 0.5f, 10, 4), natural(10, 4));
    PrLayoutContent content = solid(PrColor{0, 0, 0, 1}, 10, 4);
    prLayoutNodeSetContent(f.tree, image, &content);
    prDrawPictureRelease(content.picture);
    f.layout(px(40, 10));
    Array<uint8_t> pixels = render(f.tree, 40, 10);
    CHECK(verified(f.tree));
    CHECK(pixel(pixels, 40, 9, 2) == kClear);
    CHECK(pixel(pixels, 40, 10, 2) == kBlack);
    CHECK(pixel(pixels, 40, 19, 2) == kBlack);
    CHECK(pixel(pixels, 40, 20, 2) == kClear);
    CHECK(pixel(pixels, 40, 15, 0) == kClear);
    CHECK(pixel(pixels, 40, 15, 1) == kBlack);
    CHECK(pixel(pixels, 40, 15, 4) == kBlack);
    CHECK(pixel(pixels, 40, 15, 5) == kClear);
}

TEST_CASE("a replaced element draws its clone of a path, scaled from the view box over its natural size") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle square = block(48);
    square.width = prLayoutLengthPx(48);
    PrLayoutNaturalSize natural{.width = prLayoutUnitFromPx(24), .height = prLayoutUnitFromPx(24), .ratio = 1};
    PrLayoutNode icon = replaced(f, root, square, natural);
    PrPath* path = prPathCreate();
    prPathAppendData(path, "M2 2L22 22");
    PrLayoutContent content{};
    content.kind = PrLayoutContentKind_Path;
    PrLayoutPathPart part{.path = path, .strokeWidth = 2};
    content.path = PrLayoutPath{
        .parts = &part,
        .partCount = 1,
        .viewBox = PrVec2{24, 24},
        .color = prColor16FromColor(PrColor{1, 0, 0, 1}),
        .join = PrPathJoin_Round,
        .cap = PrPathCap_Round,
    };
    prLayoutNodeSetContent(f.tree, icon, &content);
    // The tree keeps its own clone, which shares the path's id, so the caller's path may go.
    uint64_t id = prPathId(path);
    prPathDestroy(path);
    PrLayoutContent kept = prLayoutNodeContent(f.tree, icon);
    REQUIRE(kept.kind == PrLayoutContentKind_Path);
    REQUIRE(kept.path.partCount == 1);
    CHECK(prPathId(kept.path.parts[0].path) == id);
    f.layout(px(100, 100));
    Painting painted = paintTree(f.tree);
    // The path is drawn once, stroked, under a transform that scales its view box to the box's 48 px.
    uint32_t paths = 0;
    PrAffine2 scale{};
    harnessWalkPicture(painted.picture, [&](PrDrawItem item, const PrDrawPlace&) {
        if (prDrawItemKind(item) == PrDrawItemKind_Transform)
            scale = prAffine2FromDAffine2(prDrawItemTransform(item)->affine);
        else if (prDrawItemKind(item) == PrDrawItemKind_Shape &&
                prDrawItemGeometry(item).kind == PrDrawGeometryKind_Path)
            ++paths;
    });
    CHECK(paths == 1);
    CHECK(scale.a == doctest::Approx(2));
    CHECK(scale.d == doctest::Approx(2));
    CHECK(verified(f.tree));
}

TEST_CASE("scrollbars that show while active show as their container scrolls, linger, and fade out") {
    PrLayoutScrollbarActivity* activity = prLayoutScrollbarActivityCreate();
    prLayoutScrollbarActivitySetWhileActive(activity, true);
    PrLayoutNode node = 7;
    PrLayoutSceneScroll scroll{node, scrollPx(0, 0)};
    float rest = 0;
    PrClockTime next{};
    PrLayoutScrollbarState state{};
    // A container's first frame is not activity.
    prLayoutScrollbarActivityNoteScrolls(activity, &scroll, 1, manualTime(0));
    CHECK(prLayoutScrollbarActivityStates(activity, manualTime(0), &state, 1, &rest, &next) == 0);
    CHECK(rest == 0);
    CHECK_FALSE(prLayoutScrollbarActivityShows(activity, node, manualTime(0)));
    scroll.offset = scrollPx(0, 10);
    prLayoutScrollbarActivityNoteScrolls(activity, &scroll, 1, manualTime(1000));
    REQUIRE(prLayoutScrollbarActivityStates(activity, manualTime(1000), &state, 1, &rest, &next) == 1);
    CHECK(state.opacity == 1);
    CHECK(next == manualTime(1000) + kPrLayoutScrollbarLinger);
    // Halfway through the fade.
    PrClockTime half = manualTime(1000) + kPrLayoutScrollbarLinger + kPrLayoutScrollbarFade / 2;
    REQUIRE(prLayoutScrollbarActivityStates(activity, half, &state, 1, &rest, &next) == 1);
    CHECK(state.opacity == doctest::Approx(0.5));
    CHECK(next == half);
    CHECK(prLayoutScrollbarActivityStates(activity, manualTime(3000), &state, 1, &rest, &next) == 0);
    CHECK(prClockTimeIsNone(next));
    // The pointer on a scrollbar shows it, and it lingers once the pointer leaves. A note that moves the pointer
    // nowhere new changes nothing.
    CHECK_FALSE(prLayoutScrollbarActivityNotePointer(activity, kPrLayoutNodeNone, 0, 0, 0, manualTime(4000)));
    CHECK(prLayoutScrollbarActivityNotePointer(activity, node, PrLayoutScrollFlag_Y, 0, 0, manualTime(5000)));
    CHECK_FALSE(prLayoutScrollbarActivityNotePointer(activity, node, PrLayoutScrollFlag_Y, 0, 0, manualTime(5000)));
    REQUIRE(prLayoutScrollbarActivityStates(activity, manualTime(9000), &state, 1, &rest, &next) == 1);
    CHECK(state.opacity == 1);
    CHECK(state.hovered == PrLayoutScrollFlag_Y);
    CHECK(prLayoutScrollbarActivityNotePointer(activity, kPrLayoutNodeNone, 0, 0, 0, manualTime(9000)));
    CHECK(prLayoutScrollbarActivityShows(activity, node, manualTime(9000) + kPrLayoutScrollbarLinger));
    CHECK_FALSE(prLayoutScrollbarActivityShows(activity, node,
        manualTime(9000) + kPrLayoutScrollbarLinger + kPrLayoutScrollbarFade));
    prLayoutScrollbarActivityDestroy(activity);
}

