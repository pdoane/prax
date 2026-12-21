// The fixture for the tests of Studio Kit and of the libraries over it. It holds a kit in Studio's dark theme, for a
// context and a tree that set text in the font stack of Studio's applications: Noto and the Nerd Fonts symbols. Its
// frames declare a root panel and the test's widgets.

#pragma once

#include "pr/array.h"
#include "pr/callback.h"
#include "pr/compress.h"
#include "pr/compress_select.h"
#include "pr/count_of.h"
#include "pr/draw_cpu.h"
#include "pr/draw_glyph.h"
#include "pr/draw_glyph_bitmap.h"
#include "pr/draw_glyph_svg.h"
#include "pr/draw_items.h"
#include "pr/draw_renderer.h"
#include "pr/draw_renderer_backend.h"
#include "pr/font_bundle.h"
#include "pr/font_set.h"
#include "pr/function.h"
#include "pr/gpu_memory.h"
#include "pr/image.h"
#include "pr/image_select.h"
#include "pr/kit.h"
#include "pr/kit_panel.h"
#include "pr/kit_window.h"
#include "pr/layout_frame.h"
#include "pr/layout_query.h"
#include "pr/layout_scene.h"
#include "pr/layout_tree.h"
#include "pr/mem.h"
#include "pr/string.h"
#include "pr/string_view.h"
#include "pr/text_builtin.h"
#include "pr/texture_cache.h"
#include "pr/ui.h"

#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_png.h"
#include "tools/harness/harness_resources.h"

#include "tools/harness/test.h"

using namespace harness;

PR_ASSUME_NONNULL_BEGIN

namespace harness {

using namespace pr;

// Returns true if the tree's incremental work matches a layout from scratch, and reports the first difference if not.
inline bool kitVerified(PrLayoutTree* tree) {
    PrLayoutTreeDifference difference{};
    bool same = prLayoutTreeVerify(tree, &difference);
    if (!same) {
        PrStringView what = prRawStringView(&difference.what);
        MESSAGE("node " << uint32_t(difference.node) << ": " << String(what));
        prRawStringReset(&difference.what);
    }
    return same;
}

// The pixels that KitFixture::render starts from, beneath the tree's content. render plays the scene without filling
// the canvas (PrLayoutScenePlayOptions::canvasFilled), so these pixels stand in for it.
enum {
    KitCanvas_Cleared,          // the canvas color, as a window's render pass clears to it (KitFixture::canvas)
    KitCanvas_Unfilled,         // transparent, so that the pixels show only what the content draws
};
typedef uint8_t KitCanvas;

// The fonts of a fixture's font set: the first `bundleCount` of `bundles`, which it installs, and the font system that
// it queries, if any.
struct KitFonts {
    PrFontBundle bundles[4] = {PrFontBundle_Complete, PrFontBundle_NerdFontSymbols};
    uint32_t bundleCount = 2;
    PrFontSystem* PR_NULLABLE system = nullptr;
};

// A kit with a context and tree of its own. Each frame declares the root and then runs the test's build.
struct KitFixture {
    PrFontSet* fonts;
    PrTextShaper* shaper;
    PrLayoutTree* tree;
    PrLayoutCompositor* compositor;     // presents the tree, whose frames the fixture renders
    PrUi* ui;
    PrKit* kit;

    // The memory device that the fixture renders on, and the cache on that device. The images of the kit and the images
    // of glyphs realize in the cache, each when it is first asked for. `glyphs` decodes bitmap glyphs with `images` and
    // SVG glyphs with `compress`, as an application's renderer does.
    PrGpuDevice* memory = prGpuMemoryCreate(nullptr);
    PrTextureCache* textures = cacheOn(memory);
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    PrDrawGlyphDecoderSet* glyphs = glyphDecoders(images, compress, textures);

    // Returns decoders of bitmap and SVG glyphs.
    static PrDrawGlyphDecoderSet* glyphDecoders(const PrImageCodecSet* images, const PrCompressCodecSet* compress,
            PrTextureCache* textures) {
        PrDrawGlyphDecoder* decoders[] = {
            prDrawGlyphSvgCreate(compress, textures),
            prDrawGlyphBitmapCreate(images, textures),
        };
        return prDrawGlyphDecoderSetCreate(decoders, 2);
    }

    // Returns a cache on `device` of lib/draw's colors. The cache realizes in the call that asks.
    static PrTextureCache* cacheOn(PrGpuDevice* device) {
        PrTextureCacheDesc desc = prTextureCacheDescDefault(device);
        return prTextureCacheCreate(&desc);
    }

    PrLayoutNode root = kPrLayoutNodeNone;            // a panel that fills the viewport and holds the build's widgets
    PrKitBackground background = PrKitBackground_App; // what the root is drawn on

    // The window that each round builds the root with (prKitWindow), or null for a plain panel. With a window, `root`
    // is the window's content. `parts` holds what prKitWindow returned in the last round.
    const PrKitWindow* PR_NULLABLE window = nullptr;
    PrKitWindowParts parts{};

    double time = 0;                    // in milliseconds
    VariableClock clock{&time};

    // Returns the time of the fixture's clock now.
    PrClockTime now() const { return prClockNow(&clock); }
    bool drain = false;                            // the frames drain (PrUiFrameDesc::drain)
    PrAppDisplay display = prAppDisplayDefault();  // the display that each frame is shown on
    PrAppUserPreferences preferences = prAppUserPreferencesDefault();
    PrAppInsets safeArea{};                        // the window's safe area and backdrop in each frame
    PrAppWindowBackdrop backdrop = PrAppWindowBackdrop_Opaque;
    Function<void(PrLayoutNode root)> build;

    // The edit sink that each frame sets on the root, if `edit` is not null.
    PrUiEditFn PR_NULLABLE edit = nullptr;
    void* PR_NULLABLE editContext = nullptr;

    explicit KitFixture(const KitFonts& kitFonts = KitFonts{}) {
        fonts = prFontSetCreate(nullptr);
        prFontBundleInstall(fonts, programResources(), kitFonts.bundles, kitFonts.bundleCount);
        prFontSetSetSystem(fonts, kitFonts.system);
        shaper = prTextBuiltinCreate();
        PrLayoutTreeDesc desc{.shaper = shaper, .targetPixelRatio = 1};
        tree = prLayoutTreeCreate(&desc);
        PrLayoutCompositorDesc compositorDesc{.context = this, .clock = &clock, .canvasFilled = true};
        compositor = prLayoutCompositorCreate(&compositorDesc);
        PrUiDesc uiDesc{.tree = tree, .compositor = compositor};
        ui = prUiCreate(&uiDesc);
        PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Dark, fonts);
        kit = prKitCreate(ui, &theme);
        prKitSetTextures(kit, textures);
    }

    ~KitFixture() {
        prKitDestroy(kit);
        prUiDestroy(ui);
        prLayoutCompositorDestroy(compositor);
        prLayoutTreeDestroy(tree);
        prTextShaperDestroy(shaper);
        prFontSetDestroy(fonts);
        prDrawGlyphDecoderSetDestroy(glyphs);
        prTextureCacheDestroy(textures);
        prGpuDeviceDestroy(memory);
        prImageCodecSetDestroy(images);
        prCompressCodecSetDestroy(compress);
    }

    // Runs a frame `delta` milliseconds after the previous one, in a viewport of 800 by 600 px. A frame that gives a
    // key twice fails the test, since each key names one node of the tree.
    uint32_t frame(double delta = 1000.0 / 60, uint32_t rounds = 4) {
        time += delta;
        PrUiFrameDesc desc{
            .time = now(),
            .delta = delta,
            .extent = PrVec2{float(kRenderWidth), float(kRenderHeight)},
            .drain = drain,
            .display = display,
            .preferences = preferences,
            .safeArea = safeArea,
            .backdrop = backdrop,
        };
        prUiSetRoundLimit(ui, rounds);
        auto round = [this](PrUi*, const PrUiRound*) {
            PrKitPanelStyle style{
                .box = {
                    .overflow = PrKitOverflow_Clip,
                    .place = {.width = prKitPercent(100), .height = prKitPercent(100)},
                },
                .background = background,
            };
            if (window != nullptr) {
                parts = prKitWindow(kit, *window);
                root = parts.content;
            } else {
                root = prKitPanel(kit, kPrLayoutNodeNone, {}, style);
            }
            if (edit != nullptr)
                prUiSetEditSink(ui, root, edit, editContext);
            if (build)
                build(root);
        };
        uint32_t ran = prUiFrame(ui, &desc, PR_SCOPED_CALLBACK(round));
        // The host makes the compositor's frame, which shows what the frame committed.
        prLayoutCompositorFrame(compositor);
        PrLayoutDuplicateKey duplicates[4] = {};
        uint32_t count = prLayoutTreeDuplicateKeys(tree, duplicates, 4);
        for (uint32_t i = 0; i < count && i < 4; ++i) {
            MESSAGE("duplicate key " << duplicates[i].key << " of nodes " << uint32_t(duplicates[i].first) << " and " <<
                uint32_t(duplicates[i].second));
        }
        CHECK(count == 0);
        return ran;
    }

    // Returns the border box of a node, in viewport px, at the last layout.
    PrRect bounds(PrLayoutNode node) {
        return prLayoutRectToPx(prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Viewport));
    }

    // Returns the node of the viewport's tree, at the last layout, that the interface keyed `key` among its parent's
    // children (prUiLayoutKey), or kPrLayoutNodeNone.
    PrLayoutNode find(PrUiKey key) {
        PrLayoutNode node = prLayoutTreeRoot(tree);
        while (node != kPrLayoutNodeNone) {
            PrLayoutNode parent = prLayoutNodeParent(tree, node);
            if (parent != kPrLayoutNodeNone && prLayoutNodeKey(tree, node) == prUiLayoutKey(ui, parent, key))
                return node;
            // Preorder: the first child, or else the next sibling of the node or of its nearest ancestor that has one.
            PrLayoutNode next = prLayoutNodeFirstChild(tree, node);
            while (next == kPrLayoutNodeNone && node != kPrLayoutNodeNone) {
                next = prLayoutNodeNextSibling(tree, node);
                node = prLayoutNodeParent(tree, node);
            }
            node = next;
        }
        return kPrLayoutNodeNone;
    }

    // Returns the center of a node's border box.
    PrVec2 center(PrLayoutNode node) {
        PrRect r = bounds(node);
        return PrVec2{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
    }

    void push(PrAppEvent event) {
        event.time = now();
        prUiPushEvent(ui, kPrUiViewportMain, &event);
    }
    void move(PrVec2 at) {
        push(PrAppEvent{.kind = PrAppEventKind_PointerMove, .pointer = {.position = at}});
    }
    void click(PrVec2 at, PrAppModifierFlags modifiers = 0, uint32_t clicks = 1) {
        push(PrAppEvent{
            .kind = PrAppEventKind_PointerDown,
            .modifiers = modifiers,
            .pointer = {.position = at, .clicks = clicks},
        });
        push(PrAppEvent{.kind = PrAppEventKind_PointerUp, .modifiers = modifiers, .pointer = {.position = at}});
    }
    void key(PrAppKey key, PrAppModifierFlags modifiers = 0) {
        push(PrAppEvent{.kind = PrAppEventKind_KeyDown, .modifiers = modifiers, .keyboard = {.key = key}});
        push(PrAppEvent{.kind = PrAppEventKind_KeyUp, .modifiers = modifiers, .keyboard = {.key = key}});
    }
    void type(PrStringView text) {
        push(PrAppEvent{.kind = PrAppEventKind_Text, .input = {.text = text}});
    }

    // The extent of the viewport that frames lay out in, and that render draws, in px.
    static constexpr uint32_t kRenderWidth = 800;
    static constexpr uint32_t kRenderHeight = 600;

    // Returns the color that a window's render pass would clear to beneath the last frame. It is the scene's canvas
    // color (prLayoutSceneCanvasColor), which comes from the root's background.
    PrColor canvas() {
        const PrLayoutScene* scene = prLayoutTreeScene(tree);
        PrColor color = prColorFromColor16(prLayoutSceneCanvasColor(scene));
        prLayoutSceneRelease(scene);
        return color;
    }

    // Paints the tree as the last frame laid it out and committed it, as the compositor's frame shows it, and renders
    // it on the CPU, at one target pixel per px. `*rgba` receives kRenderWidth by kRenderHeight pixels of Rgba8, row by
    // row. `canvas` sets the pixels beneath the content. Returns false if rendering fails.
    bool render(Array<uint8_t>* rgba, KitCanvas canvas = KitCanvas_Cleared) {
        PrDrawRendererOptions rendererOptions = prDrawRendererOptionsDefault();
        rendererOptions.glyphDecoders = glyphs;
        PrDrawExecutor* executor = nullptr;
        PrDrawRenderer* renderer = nullptr;
        PrStatus created = prDrawCpuCreate(memory, nullptr, &executor);
        if (created == PrStatus_Ok)
            created = prDrawRendererCreate(executor, &rendererOptions, &renderer);
        if (created != PrStatus_Ok)
            return false;
        PrLayoutPlayer* player = prLayoutPlayerCreate();
        PrDrawPlay play{};
        prLayoutCompositorPlay(compositor, 0, prAffine2Identity(), player, &play);
        rgba->clear();
        rgba->resize(kRenderWidth * kRenderHeight * 4);
        if (canvas == KitCanvas_Cleared) {
            // Rgba8 holds premultiplied values.
            PrColor fill = this->canvas();
            auto channel = [&](float value) { return uint8_t(value * fill.a * 255 + 0.5f); };
            uint8_t clear[4] = {channel(fill.r), channel(fill.g), channel(fill.b), uint8_t(fill.a * 255 + 0.5f)};
            // One pixel, then the filled part copied after itself until it covers the target.
            uint8_t* out = rgba->data();
            size_t size = rgba->count();
            prMemCopy(out, clear, 4);
            for (size_t filled = 4; filled < size; filled *= 2)
                prMemCopy(out + filled, out, filled < size - filled ? filled : size - filled);
        }
        PrPixels pixels{rgba->data(), size_t(kRenderWidth) * 4, {kRenderWidth, kRenderHeight}};
        bool rendered = prDrawRendererRenderPixels(renderer, &play, pixels, PrPixelFormat_Rgba8) == PrStatus_Ok;
        prLayoutPlayerDestroy(player);
        prDrawRendererDestroy(renderer);
        return rendered;
    }

    // Renders the tree (render) and writes it to `path` as a PNG, so that a person can see what a test drove. Returns
    // false if it cannot.
    bool screenshot(const char* path) {
        Array<uint8_t> rgba;
        return render(&rgba) &&
            harnessWritePng(path, PrPixelView{rgba.data(), size_t(kRenderWidth) * 4, {kRenderWidth, kRenderHeight}});
    }

    // Returns the number of items that painting the tree records, including those of the pictures that it plays.
    uint32_t paintedItems() {
        const PrDrawPicture* picture = prLayoutTreePaint(tree);
        uint32_t count = itemsOf(prDrawPictureItems(picture));
        prDrawPictureRelease(picture);
        return count;
    }

    // Returns the number of `items`, their children and the items of the pictures that they play.
    static uint32_t itemsOf(PrDrawItems items) {
        uint32_t count = 0;
        for (PrDrawItem item : items) {
            ++count;
            if (prDrawItemKind(item) == PrDrawItemKind_Embed)
                count += itemsOf(prDrawPictureItems(prDrawItemEmbed(item)->picture));
            else if (prDrawItemIsScope(item))
                count += itemsOf(prDrawItemChildren(item));
        }
        return count;
    }
};

} // namespace harness

PR_ASSUME_NONNULL_END
