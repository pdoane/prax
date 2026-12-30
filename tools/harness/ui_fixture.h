// The fixture for the interaction tests: a tree with no text, a context for it, and helpers that declare boxes and
// queue input.

#pragma once

#include "pr/function.h"
#include "pr/layout_frame.h"
#include "pr/layout_style.h"
#include "pr/layout_tree.h"
#include "pr/ui.h"

#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

PR_ASSUME_NONNULL_BEGIN

namespace harness {

using namespace pr;

// A context for a tree of boxes in an 800 by 600 px viewport. Each frame declares the tree that the test's build
// function gives.
struct UiFixture {
    PrLayoutTree* tree;
    PrLayoutCompositor* compositor;     // presents the tree, on the fixture's clock
    PrUi* ui;
    double time = 0;                    // in milliseconds
    VariableClock clock{&time};

    // Returns the time of the fixture's clock now.
    PrClockTime now() const { return prClockNow(&clock); }
    PrLayoutNode root = kPrLayoutNodeNone;
    PrUiViewport viewport = kPrUiViewportMain;     // the viewport that the queued input comes from
    PrAppUserPreferences preferences{};            // scrollbars that take no room, unless a test sets otherwise
    bool drain = false;                            // the frames drain (PrUiFrameDesc::drain)
    PrAppInsets safeArea{};                        // the window's safe area and backdrop in each frame
    PrAppWindowBackdrop backdrop = PrAppWindowBackdrop_Opaque;
    bool buildsRoot = false;                       // the build creates the root, as a window's does, not the fixture
    Function<void()> build;

    // True for a test whose frames give a key twice on purpose. Otherwise a frame that gives a key twice fails the
    // test, since each key names one node of the tree (prLayoutTreeDuplicateKeys).
    bool allowsDuplicates = false;

    UiFixture() : UiFixture(PrLayoutTreeDesc{.targetPixelRatio = 1}) {}

    // A context for a tree of `desc`, as one with a font and a shaper that lays out text.
    explicit UiFixture(const PrLayoutTreeDesc& desc) {
        tree = prLayoutTreeCreate(&desc);
        PrLayoutCompositorDesc compositorDesc{.context = this, .clock = &clock};
        compositor = prLayoutCompositorCreate(&compositorDesc);
        PrUiDesc uiDesc{.tree = tree, .compositor = compositor};
        ui = prUiCreate(&uiDesc);
    }

    ~UiFixture() {
        prUiDestroy(ui);
        prLayoutCompositorDestroy(compositor);
        prLayoutTreeDestroy(tree);
    }

    // Runs a frame of at most `rounds` rounds, `delta` milliseconds after the previous frame. Each round declares a
    // root and calls the test's build function. Returns the number of rounds run.
    uint32_t frame(double delta = 1000.0 / 60, uint32_t rounds = 4) {
        uint32_t ran = run(delta, rounds);
        if (!allowsDuplicates)
            CHECK(prLayoutTreeDuplicateKeys(tree, nullptr, 0) == 0);
        return ran;
    }

    // Runs the frame that frame describes, and returns the number of rounds run.
    uint32_t run(double delta, uint32_t rounds) {
        time += delta;
        PrUiFrameDesc desc{
            .time = now(),
            .delta = delta,
            .extent = PrVec2{800, 600},
            .drain = drain,
            .display = prAppDisplayDefault(),
            .preferences = preferences,
            .safeArea = safeArea,
            .backdrop = backdrop,
        };
        prUiSetRoundLimit(ui, rounds);
        uint32_t ran = prUiFrame(ui, &desc, [](void* context, PrUi*, const PrUiRound*) {
            UiFixture* f = static_cast<UiFixture*>(context);
            if (!f->buildsRoot)
                f->root = prLayoutTreeFrameElement(f->tree, kPrLayoutNodeNone, 0, f->rootStyle());
            if (f->build)
                f->build();
        }, this);
        // The host makes the compositor's frame, which shows what the frame committed.
        prLayoutCompositorFrame(compositor);
        return ran;
    }

    PrLayoutStyleIndex rootStyle() {
        PrLayoutBoxStyle box = prLayoutBoxStyleDefault();
        box.display = PrLayoutDisplay_Block;
        box.position = PrLayoutPosition_Relative;
        box.width = prLayoutLengthPx(800);
        box.height = prLayoutLengthPx(600);
        return styleOf(box);
    }

    PrLayoutStyleIndex styleOf(const PrLayoutBoxStyle& box, int32_t zIndex = 0, bool zIndexed = false) {
        PrLayoutStyle record = prLayoutStyleDefault();
        PrLayoutBoxStyle b = box;
        b.zIndexed = zIndexed;
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &b);
        if (zIndexed) {
            PrLayoutEffectStyle effects = prLayoutEffectStyleDefault();
            effects.zIndex = zIndex;
            record.groups[PrLayoutGroup_Effect] = prLayoutEffectStyleIntern(tree, &effects);
        }
        return prLayoutStyleIntern(tree, &record);
    }

    // Creates an absolutely positioned box of `w` by `h` px at `x`, `y` in its parent, with `flags`.
    PrLayoutNode box(PrLayoutNode parent, float x, float y, float w, float h, PrUiFlags flags = 0, PrUiKey key = 0,
            int32_t zIndex = 0, bool zIndexed = false) {
        PrLayoutBoxStyle b = prLayoutBoxStyleDefault();
        b.display = PrLayoutDisplay_Block;
        b.position = PrLayoutPosition_Absolute;
        b.inset[PrRectSide_Left] = prLayoutLengthPx(x);
        b.inset[PrRectSide_Top] = prLayoutLengthPx(y);
        b.width = prLayoutLengthPx(w);
        b.height = prLayoutLengthPx(h);
        return prUiElement(ui, parent, key, styleOf(b, zIndex, zIndexed), flags);
    }

    // Creates a block of `w` by `h` px in flow, with `flags`.
    PrLayoutNode block(PrLayoutNode parent, float w, float h, PrUiFlags flags = 0) {
        PrLayoutBoxStyle b = prLayoutBoxStyleDefault();
        b.display = PrLayoutDisplay_Block;
        b.width = prLayoutLengthPx(w);
        b.height = prLayoutLengthPx(h);
        return prUiElement(ui, parent, 0, styleOf(b), flags);
    }

    // Creates a scroll container of `w` by `h` px at `x`, `y` that holds a block of `contentW` by `contentH` px.
    PrLayoutNode scroller(PrLayoutNode parent, float x, float y, float w, float h, float contentW, float contentH,
            PrLayoutNode* PR_NULLABLE content = nullptr) {
        PrLayoutBoxStyle b = prLayoutBoxStyleDefault();
        b.display = PrLayoutDisplay_Block;
        b.position = PrLayoutPosition_Absolute;
        b.inset[PrRectSide_Left] = prLayoutLengthPx(x);
        b.inset[PrRectSide_Top] = prLayoutLengthPx(y);
        b.width = prLayoutLengthPx(w);
        b.height = prLayoutLengthPx(h);
        b.overflowX = PrLayoutOverflow_Scroll;
        b.overflowY = PrLayoutOverflow_Scroll;
        PrLayoutNode node = prUiElement(ui, parent, 0, styleOf(b), PrUiFlag_Scrollable);
        PrLayoutBoxStyle c = prLayoutBoxStyleDefault();
        c.display = PrLayoutDisplay_Block;
        c.width = prLayoutLengthPx(contentW);
        c.height = prLayoutLengthPx(contentH);
        PrLayoutNode inner = prUiElement(ui, node, 0, styleOf(c), 0);
        if (content != nullptr)
            *content = inner;
        return node;
    }

    void push(PrAppEvent event) {
        event.time = now();
        prUiPushEvent(ui, viewport, &event);
    }
    void move(float x, float y) {
        push(PrAppEvent{.kind = PrAppEventKind_PointerMove, .pointer = {.position = PrVec2{x, y}}});
    }
    void down(float x, float y, uint8_t button = 0) {
        push(PrAppEvent{.kind = PrAppEventKind_PointerDown, .pointer = {.position = PrVec2{x, y}, .button = button}});
    }
    void up(float x, float y, uint8_t button = 0) {
        push(PrAppEvent{.kind = PrAppEventKind_PointerUp, .pointer = {.position = PrVec2{x, y}, .button = button}});
    }
    void press(float x, float y, uint8_t button = 0, uint32_t clicks = 1) {
        push(PrAppEvent{
            .kind = PrAppEventKind_PointerDown,
            .pointer = {.position = PrVec2{x, y}, .button = button, .clicks = clicks},
        });
        up(x, y, button);
    }
    // Queues an event of the finger `id`, the first of which is primary.
    void finger(PrAppEventKind kind, float x, float y, uint32_t id = 0) {
        push(PrAppEvent{
            .kind = kind,
            .pointer = {
                .position = PrVec2{x, y},
                .type = PrAppPointerType_Touch,
                .primary = id == 0,
                .clicks = kind == PrAppEventKind_PointerDown ? 1u : 0u,
                .id = id,
            },
        });
    }
    void tap(float x, float y) {
        finger(PrAppEventKind_PointerDown, x, y);
        finger(PrAppEventKind_PointerUp, x, y);
    }
    // Moves a finger from `from` to `to` in `steps` frames of `delta` ms, with the finger down at the end of it.
    void swipe(PrVec2 from, PrVec2 to, int steps = 10, double delta = 10) {
        finger(PrAppEventKind_PointerDown, from.x, from.y);
        frame(delta);
        for (int i = 1; i <= steps; ++i) {
            float t = float(i) / float(steps);
            finger(PrAppEventKind_PointerMove, from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t);
            frame(delta);
        }
    }
    void key(PrAppKey key, PrAppModifierFlags modifiers = 0) {
        push(PrAppEvent{.kind = PrAppEventKind_KeyDown, .modifiers = modifiers, .keyboard = {.key = key}});
        push(PrAppEvent{.kind = PrAppEventKind_KeyUp, .modifiers = modifiers, .keyboard = {.key = key}});
    }
    void text(const char* text) {
        push(PrAppEvent{.kind = PrAppEventKind_Text, .input = {.text = text}});
    }
    // Queues a turn of a mouse wheel at the fixture's time, which reports no gesture, or a trackpad's scroll of
    // `phase`.
    void wheel(float x, float y, float dx, float dy, PrAppScrollPhase phase = PrAppScrollPhase_None) {
        push(PrAppEvent{
            .kind = PrAppEventKind_Scroll,
            .time = now(),
            .scroll = {.position = PrVec2{x, y}, .delta = PrVec2{dx, dy}, .phase = phase},
        });
    }
};

} // namespace harness

PR_ASSUME_NONNULL_END
