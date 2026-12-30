#include "pr/alloc.h"
#include "pr/draw_commands.h"
#include "pr/draw_list.h"
#include "pr/hash.h"
#include "pr/layout_query.h"
#include "pr/layout_scroller.h"
#include "pr/mem.h"
#include "pr/ui.h"

#include "tools/harness/app_drag_window.h"
#include "tools/harness/ui_fixture.h"

#include "tools/harness/test.h"

using namespace harness;

extern "C" int prTestUiCApi(void);
extern "C" int prTestUiBuilderCApi(void);

namespace pr_impl {

namespace {

// The phases that a sink saw, by the control they were reported on.
struct Reports {
    struct Report {
        PrLayoutNode control;
        PrUiEditPhase phase;
    };
    Array<Report> seen;

    static void record(void* context, PrLayoutNode control, PrUiEditPhase phase) {
        static_cast<Reports*>(context)->seen.push(Report{.control = control, .phase = phase});
    }
};

// The owner of a recipe for a box of some width. It counts the groups that the recipe made and the lookups that the
// record cache missed.
struct Maker {
    mutable uint32_t made = 0;
    uint32_t missed = 0;
};

// Writes a box whose width in px is the recipe's bytes, and counts the group on its owner.
void makeBox(const void* owner, const void* bytes, void* value) {
    ++static_cast<const Maker*>(owner)->made;
    static_cast<PrLayoutBoxStyle*>(value)->width = prLayoutLengthPx(*static_cast<const float*>(bytes));
}

// The identities of the recipe's type and of the part's.
const char kWidthType = 0;
const char kPartType = 0;

// Returns the record of a box `width` px wide that `owner` makes, from the record cache if the last frame made it at
// this place in the round.
PrLayoutStyleIndex widthStyle(PrUi* ui, Maker& owner, float width) {
    PrLayoutStyleIndex style = 0;
    const void* kept = prUiRecordFind(ui, &kPartType, &owner, &style);
    if (kept != nullptr && prMemEquals(kept, &width, sizeof width))
        return style;
    PrUiPart part{.type = &kPartType, .owner = &owner, .bytes = &width, .size = uint32_t(sizeof width)};
    ++owner.missed;
    PrUiGroupRecipe recipe{
        .type = &kWidthType,
        .bytes = &width,
        .size = uint32_t(sizeof width),
        .kind = PrLayoutGroup_Box,
        .make = makeBox,
        .owner = &owner,
    };
    PrLayoutStyle record = prLayoutStyleDefault();
    record.groups[PrLayoutGroup_Box] = prUiGroup(ui, &recipe);
    return prUiRecordStore(ui, &part, prLayoutStyleIntern(prUiTree(ui), &record), 0);
}

// An application that counts the references to its sources, and a window of it.
struct CountingApp {
    PrApp app{};
    int32_t references = 0;
};

struct CountingWindow : PrAppWindow {
    mutable CountingApp counting;

    CountingWindow() : PrAppWindow{} {
        appFn = [](const PrAppWindow* window) -> PrApp* {
            return &static_cast<const CountingWindow*>(window)->counting.app;
        };
        counting.app.dataRetainFn = [](PrApp* app, PrAppDataSource) {
            ++reinterpret_cast<CountingApp*>(app)->references;
        };
        counting.app.dataReleaseFn = [](PrApp* app, PrAppDataSource) {
            --reinterpret_cast<CountingApp*>(app)->references;
        };
    }
};

// A panel of rows, each a tracked build that its library builds again alone: a row's child is wider while the row is
// hovered. The panel's build may provide a context, read the hover of a row's child, or leave its rows unrebuildable.
struct PartsScene {
    UiFixture f;
    PrLayoutNode rows[3] = {};
    PrLayoutNode leaves[3] = {};
    uint32_t panelBuilds = 0;
    uint32_t rowBuilds[3] = {};
    bool provides = false;
    bool readsLeaf = false;
    bool rebuildable = true;
    PrUiTrackType type{.holds = nullptr, .rebuild = rebuildRow};

    static void rebuildRow(void* context, PrUi*, PrLayoutNode node) {
        PartsScene& s = *static_cast<PartsScene*>(context);
        for (uint32_t i = 0; i < 3; ++i) {
            if (s.rows[i] == node)
                s.buildRow(i);
        }
    }

    void buildRow(uint32_t i) {
        ++rowBuilds[i];
        prUiTrackBegin(f.ui, rows[i], rebuildable ? &type : nullptr, this);
        leaves[i] = f.box(rows[i], 0, 0, prUiIsHovered(f.ui, rows[i]) ? 20 : 10, 10);
        prUiTrackEnd(f.ui, rows[i]);
    }

    PartsScene() {
        f.build = [this] {
            PrLayoutNode panel = f.box(f.root, 0, 0, 200, 200);
            if (prUiKeep(f.ui, panel))
                return;
            ++panelBuilds;
            prUiTrackBegin(f.ui, panel, nullptr, nullptr);
            if (provides)
                prUiProvide(f.ui, panel, &panelBuilds, 1, sizeof(int));
            for (uint32_t i = 0; i < 3; ++i) {
                rows[i] = f.box(panel, 0, float(i) * 40, 100, 30);
                if (!prUiKeep(f.ui, rows[i]))
                    buildRow(i);
            }
            if (readsLeaf)
                prUiIsHovered(f.ui, leaves[1]);
            prUiTrackEnd(f.ui, panel);
        };
    }
};

// A scene of memos in lib/ui's C API: a panel whose inputs are a count of rows and a title after them, and rows whose
// inputs are a width, each wider while it is hovered, and each reporting whether it was clicked.
struct MemoScene {
    UiFixture f;
    uint32_t panelBuilds = 0;
    uint32_t rowBuilds = 0;
    uint32_t rows = 3;
    PrStringView title = "rows";
    PrLayoutNode panel = kPrLayoutNodeNone;
    PrLayoutNode rowNodes[4] = {};
    uint32_t clicked = 0;

    // A row's inputs, and the panel's, which its title's bytes follow.
    PR_NO_PADDING_BEGIN
    struct RowInputs {
        float width;
    };
    struct PanelInputs {
        uint32_t rows;
        uint32_t titleSize;
    };
    PR_NO_PADDING_END

    static void buildRow(void* context, PrUi* ui, PrLayoutNode root, const void* inputs, void* result) {
        MemoScene& s = *static_cast<MemoScene*>(context);
        ++s.rowBuilds;
        const RowInputs& row = *static_cast<const RowInputs*>(inputs);
        float width = prUiIsHovered(ui, root) ? row.width * 2 : row.width;
        PrLayoutBoxStyle b = prLayoutBoxStyleDefault();
        b.display = PrLayoutDisplay_Block;
        b.width = prLayoutLengthPx(width);
        b.height = prLayoutLengthPx(30);
        prLayoutTreeFrameSetStyle(s.f.tree, root, s.f.styleOf(b));
        prUiSetFlags(ui, root, PrUiFlag_Pressable);
        if (result != nullptr)
            *static_cast<bool*>(result) = prUiClicked(ui, root, 0);
    }

    static void buildPanel(void* context, PrUi* ui, PrLayoutNode root, const void* inputs, void*) {
        MemoScene& s = *static_cast<MemoScene*>(context);
        ++s.panelBuilds;
        const PanelInputs& panel = *static_cast<const PanelInputs*>(inputs);
        PrLayoutBoxStyle b = prLayoutBoxStyleDefault();
        b.display = PrLayoutDisplay_Block;
        prLayoutTreeFrameSetStyle(s.f.tree, root, s.f.styleOf(b));
        // The title is read from the memo's copy of the inputs, after the struct.
        const char* title = reinterpret_cast<const char*>(&panel + 1);
        prLayoutTreeFrameText(s.f.tree, root, 0, PrStringView{title, panel.titleSize});
        static constexpr PrUiMemoType kRow{.build = buildRow};
        for (uint32_t i = 0; i < panel.rows; ++i) {
            RowInputs row{.width = 100};
            PrUiMemoDesc desc{.type = &kRow, .context = &s, .inputs = &row, .size = uint32_t(sizeof row)};
            s.rowNodes[i] = prUiMemo(ui, root, &desc);
        }
    }

    MemoScene() {
        f.build = [this] {
            static constexpr PrUiMemoType kPanel{.build = buildPanel};
            uint8_t bytes[64];
            PanelInputs inputs{.rows = rows, .titleSize = uint32_t(title.size)};
            prMemCopy(bytes, &inputs, sizeof inputs);
            prMemCopy(bytes + sizeof inputs, title.data, title.size);
            PrUiMemoDesc desc{
                .type = &kPanel,
                .context = this,
                .inputs = bytes,
                .size = uint32_t(sizeof inputs + title.size),
            };
            panel = prUiMemo(f.ui, f.root, &desc);
        };
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the public headers compile as C") {
    CHECK(prTestUiCApi() == 0);
}

TEST_CASE("a builder creates and styles elements from C, and keeps a memo whose inputs hold") {
    CHECK(prTestUiBuilderCApi() == 0);
}

TEST_CASE("a frame's description from a window's frame takes its time, extent, display and preferences") {
    PrAppFrame frame{
        .time = manualTime(2000),
        .delta = 500,
        .extent = PrVec2{300, 200},
        .display = {.pixelRatio = 2},
        .preferences = {.scrollbarsTakeSpace = true},
    };
    PrUiFrameDesc desc = prUiFrameDescFromAppFrame(&frame);
    CHECK(desc.time == manualTime(2000));
    CHECK(desc.delta == 500);
    CHECK(desc.extent.x == 300);
    CHECK(!desc.drain);
    frame.drain = true;
    CHECK(prUiFrameDescFromAppFrame(&frame).drain);
    CHECK(desc.display.pixelRatio == 2);
    CHECK(desc.preferences.scrollbarsTakeSpace);
}

TEST_CASE("a context's first round routes nothing, and the next routes what was queued") {
    UiFixture f;
    PrLayoutNode button = kPrLayoutNodeNone;
    bool clicked = false;
    f.build = [&] {
        button = f.box(f.root, 10, 10, 100, 40, PrUiFlag_Pressable);
        clicked = clicked || prUiClicked(f.ui, button, 0);
    };
    f.press(20, 20);
    // The first round lays out the tree. The second routes the press, the third routes the release, and the fourth
    // settles.
    CHECK(f.frame() == 4);
    CHECK(clicked);
    CHECK_FALSE(prUiOutput(f.ui).wantsFrame);
}

TEST_CASE("a press and its release are rounds of their own, and a round that settles follows the release") {
    UiFixture f;
    Array<String> seen;
    f.build = [&] {
        PrLayoutNode button = f.box(f.root, 10, 10, 100, 40, PrUiFlag_Pressable);
        if (prUiIsPressed(f.ui, button, 0))
            seen.push("pressed");
        if (prUiClicked(f.ui, button, 0))
            seen.push("clicked");
        if (prUiActivated(f.ui, button))
            seen.push("activated");
    };
    f.frame();
    f.press(20, 20);
    CHECK(f.frame() == 3);
    CHECK(seen == Array<String>({"pressed", "clicked", "activated"}));
}

TEST_CASE("a round that reads a node's extent runs again if its layout changes the extent, as far as the limit") {
    UiFixture f;
    float width = 100;
    Array<float> read;
    f.build = [&] {
        PrLayoutNode node = f.block(f.root, width, 40);
        PrVec2 extent{};
        bool measured = prUiExtent(f.ui, node, PrUiAxisFlag_Both, &extent);
        read.push(measured ? extent.x : -1);
    };
    // The first round reads no extent, and the round after it reads the one that the first laid out.
    CHECK(f.frame() == 2);
    CHECK(read == Array<float>({-1, 100}));
    // A frame whose layout keeps the extent runs one round.
    read.clear();
    CHECK(f.frame() == 1);
    width = 140;
    read.clear();
    CHECK(f.frame() == 2);
    CHECK(read == Array<float>({100, 140}));
    // A frame stops at its limit, whatever the extent.
    width = 180;
    CHECK(f.frame(1000.0 / 60, 1) == 1);
}

TEST_CASE("a frame that drains resolves all of its queued input, past the round limit") {
    UiFixture f;
    uint32_t clicks = 0;
    f.build = [&] {
        PrLayoutNode button = f.box(f.root, 10, 10, 200, 40, PrUiFlag_Pressable);
        if (prUiClicked(f.ui, button, 0))
            ++clicks;
    };
    f.frame();
    // A frame of the user's input stops at its limit, and leaves the rest of a burst queued for the next frame.
    for (uint32_t i = 0; i < 5; ++i)
        f.press(20, 20);
    f.frame();
    CHECK(clicks < 5);
    CHECK(prUiOutput(f.ui).wantsFrame);
    CHECK(prUiOutput(f.ui).settling);
    // A frame that drains resolves the rest.
    f.drain = true;
    f.frame();
    CHECK(clicks == 5);
    CHECK_FALSE(prUiOutput(f.ui).wantsFrame);
    CHECK_FALSE(prUiOutput(f.ui).settling);
}

TEST_CASE("a round asked for this frame runs in it, and one asked for the next frame waits for it unless the frame drains") {
    UiFixture f;
    PrUiRoundTiming timing = PrUiRoundTiming_ThisFrame;
    bool ask = false;
    f.build = [&] {
        if (ask)
            prUiRequestRound(f.ui, timing);
        ask = false;
    };
    f.frame();
    ask = true;
    CHECK(f.frame() == 2);
    CHECK_FALSE(prUiOutput(f.ui).wantsFrame);
    // The next frame runs a round that can lag.
    timing = PrUiRoundTiming_NextFrame;
    ask = true;
    CHECK(f.frame() == 1);
    CHECK(prUiOutput(f.ui).wantsFrame);
    CHECK(prUiOutput(f.ui).settling);
    CHECK(f.frame() == 1);
    CHECK_FALSE(prUiOutput(f.ui).wantsFrame);
    // A frame that drains runs it at once.
    f.drain = true;
    ask = true;
    CHECK(f.frame() == 2);
    CHECK_FALSE(prUiOutput(f.ui).wantsFrame);
}

TEST_CASE("a build's activation resolves in the frame's next round, and the frame shows what it produced") {
    UiFixture f;
    bool activate = false;
    bool open = true;
    PrLayoutNode panel = kPrLayoutNodeNone;
    f.build = [&] {
        // The panel shows until the button is activated, which closes it once the panel has been built.
        panel = open ? f.box(f.root, 10, 60, 200, 40) : kPrLayoutNodeNone;
        PrLayoutNode button = f.box(f.root, 10, 10, 200, 40, PrUiFlag_Pressable);
        if (prUiActivated(f.ui, button))
            open = false;
        if (activate)
            prUiActivate(f.ui, button);
        activate = false;
    };
    f.frame();
    activate = true;
    CHECK(f.frame() == 3);
    CHECK_FALSE(open);
    CHECK(panel == kPrLayoutNodeNone);
    CHECK_FALSE(prUiOutput(f.ui).wantsFrame);
}

TEST_CASE("a focus group is one stop of Tab traversal, entered at its default item or the item that last had focus") {
    UiFixture f;
    constexpr PrUiFlags kItem = PrUiFlag_Focusable | PrUiFlag_Pressable;
    PrLayoutNode before = kPrLayoutNodeNone;
    PrLayoutNode after = kPrLayoutNodeNone;
    PrLayoutNode items[3] = {};
    uint32_t chosen = 1;
    bool defaults = true;
    f.build = [&] {
        before = f.box(f.root, 0, 0, 40, 20, kItem);
        PrLayoutNode group = f.box(f.root, 0, 30, 200, 20, PrUiFlag_FocusGroupX);
        for (uint32_t i = 0; i < 3; ++i) {
            PrUiFlags flags = kItem | (defaults && i == chosen ? PrUiFlag_FocusDefault : 0);
            items[i] = f.box(group, float(i) * 50, 0, 40, 20, flags);
        }
        after = f.box(f.root, 0, 60, 40, 20, kItem);
    };
    f.frame();
    f.press(10, 10);
    f.frame();
    REQUIRE(prUiFocus(f.ui) == before);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == items[1]);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == after);
    f.key(PrAppKey_Tab, PrAppModifierFlag_Shift);
    f.frame();
    CHECK(prUiFocus(f.ui) == items[1]);

    // Without a default item, Tab returns to the item that last had focus.
    defaults = false;
    f.key(PrAppKey_Right);
    f.frame();
    CHECK(prUiFocus(f.ui) == items[2]);
    f.key(PrAppKey_Tab, PrAppModifierFlag_Shift);
    f.frame();
    CHECK(prUiFocus(f.ui) == before);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == items[2]);
}

TEST_CASE("a focus group's arrows move along its axes, wrap at either end, and activate the item if it asks") {
    UiFixture f;
    constexpr PrUiFlags kItem = PrUiFlag_Focusable | PrUiFlag_Pressable;
    PrLayoutNode items[4] = {};
    uint32_t chosen = 0;
    uint32_t shown = 0;
    f.build = [&] {
        shown = chosen;
        PrLayoutNode group = f.box(f.root, 0, 0, 40, 200, PrUiFlag_FocusGroupY | PrUiFlag_FocusActivates);
        for (uint32_t i = 0; i < 4; ++i) {
            // The third item is disabled, and the arrows pass over it.
            PrUiFlags flags = kItem | (i == 2 ? PrUiFlag_Disabled : 0);
            items[i] = f.box(group, 0, float(i) * 50, 40, 20, flags);
            if (prUiActivated(f.ui, items[i]))
                chosen = i;
        }
    };
    f.frame();
    f.press(10, 10);
    f.frame();
    f.key(PrAppKey_Down);
    f.frame();
    CHECK(prUiFocus(f.ui) == items[1]);
    CHECK(chosen == 1);
    // The round that routed the key activated the item, so the frame shows it.
    CHECK(shown == 1);
    f.key(PrAppKey_Down);
    f.frame();
    CHECK(prUiFocus(f.ui) == items[3]);
    f.key(PrAppKey_Down);
    f.frame();
    CHECK(prUiFocus(f.ui) == items[0]);
    f.key(PrAppKey_Up);
    f.frame();
    CHECK(chosen == 3);
    f.key(PrAppKey_Home);
    f.frame();
    CHECK(chosen == 0);
    f.key(PrAppKey_End);
    f.frame();
    CHECK(chosen == 3);
    // The group takes no arrows across its axis.
    f.key(PrAppKey_Left);
    f.frame();
    CHECK(prUiFocus(f.ui) == items[3]);
}

TEST_CASE("a node with no interest passes the press to the pressable node around it") {
    UiFixture f;
    PrLayoutNode button = kPrLayoutNodeNone;
    PrLayoutNode label = kPrLayoutNodeNone;
    bool clicked = false;
    f.build = [&] {
        button = f.box(f.root, 10, 10, 200, 40, PrUiFlag_Pressable);
        label = f.box(button, 5, 5, 50, 20);
        clicked = clicked || prUiClicked(f.ui, button, 0);
    };
    f.frame();
    f.press(20, 20);
    f.frame();
    CHECK(clicked);
    CHECK(prUiIsHovered(f.ui, label));
    CHECK(prUiIsHovered(f.ui, button));
    CHECK(prUiIsHovered(f.ui, f.root));
}

TEST_CASE("flags added to a node join those that the round set, and a later round starts from none") {
    UiFixture f;
    PrLayoutNode node = kPrLayoutNodeNone;
    bool adding = true;
    PrUiFlags seen = 0;
    f.build = [&] {
        node = f.box(f.root, 10, 10, 200, 40, PrUiFlag_Pressable);
        if (adding)
            prUiAddFlags(f.ui, node, PrUiFlag_Focusable);
        seen = prUiFlags(f.ui, node);
    };
    f.frame();
    CHECK(seen == (PrUiFlag_Pressable | PrUiFlag_Focusable));
    adding = false;
    f.frame();
    CHECK(seen == PrUiFlag_Pressable);
}

TEST_CASE("the pointer hits what paints on top: a later sibling, and a box of a higher z-index") {
    UiFixture f;
    PrLayoutNode under = kPrLayoutNodeNone;
    PrLayoutNode over = kPrLayoutNodeNone;
    bool raised = false;
    PrLayoutNode clicked = kPrLayoutNodeNone;
    f.build = [&] {
        under = f.box(f.root, 0, 0, 100, 100, PrUiFlag_Pressable, 0, raised ? 5 : 0, raised);
        over = f.box(f.root, 50, 50, 100, 100, PrUiFlag_Pressable);
        const PrLayoutNode kNodes[] = {under, over};
        for (PrLayoutNode node : kNodes) {
            if (prUiClicked(f.ui, node, 0))
                clicked = node;
        }
    };
    f.frame();
    f.press(75, 75);
    f.frame();
    CHECK(clicked == over);
    raised = true;
    f.frame();
    f.press(75, 75);
    f.frame();
    CHECK(clicked == under);
}

TEST_CASE("a press goes to a node turned in perspective where it is drawn, and maps into its plane") {
    UiFixture f;
    PrLayoutNode stage = kPrLayoutNodeNone;
    PrLayoutNode card = kPrLayoutNodeNone;
    PrLayoutNode clicked = kPrLayoutNodeNone;
    // rotateY(60deg) of a 200 px card about its center, under a perspective of 200 px about the same center: the left
    // edge comes toward the eye and lands at x = 11.8, and the right edge goes away and lands at x = 134.9.
    PrLayoutTransformList list{};
    list.count = 1;
    list.functions[0].kind = PrLayoutTransformKind_Rotate;
    list.functions[0].values[1] = 1;
    list.functions[0].values[3] = 1.0471976f;
    auto styled = [&](float perspective, const PrLayoutTransform* transform) {
        PrLayoutBoxStyle box = prLayoutBoxStyleDefault();
        box.display = PrLayoutDisplay_Block;
        box.position = PrLayoutPosition_Absolute;
        box.width = prLayoutLengthPx(200);
        box.height = prLayoutLengthPx(200);
        box.transformed = 1;
        PrLayoutEffectStyle effects = prLayoutEffectStyleDefault();
        effects.perspective = perspective;
        if (transform != nullptr)
            effects.transform = *transform;
        PrLayoutStyle record = prLayoutStyleDefault();
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
        record.groups[PrLayoutGroup_Effect] = prLayoutEffectStyleIntern(f.tree, &effects);
        return prLayoutStyleIntern(f.tree, &record);
    };
    PrLayoutTransform turn = prLayoutTransformListTransform(&list);
    f.build = [&] {
        stage = prUiElement(f.ui, f.root, 0, styled(200, nullptr), PrUiFlag_Pressable);
        card = prUiElement(f.ui, stage, 0, styled(0, &turn), PrUiFlag_Pressable);
        const PrLayoutNode kNodes[] = {stage, card};
        for (PrLayoutNode node : kNodes) {
            if (prUiClicked(f.ui, node, 0))
                clicked = node;
        }
    };
    f.frame();
    f.press(20, 100);
    f.frame();
    CHECK(clicked == card);
    // Without the perspective the far edge would reach x = 150.
    f.press(145, 100);
    f.frame();
    CHECK(clicked == stage);
    // The point at x = 20 lands on the card 5.5 px from its left edge, on its middle line.
    PrVec2 local{};
    REQUIRE(prUiLocalPoint(f.ui, card, PrVec2{20, 100}, &local));
    CHECK(double(local.x) == doctest::Approx(5.483).epsilon(0.01));
    CHECK(double(local.y) == doctest::Approx(100).epsilon(0.01));
}

TEST_CASE("a transparent node lets the pointer through, and a subtree transparent one its whole subtree") {
    UiFixture f;
    PrLayoutNode under = kPrLayoutNodeNone;
    PrUiFlags overlay = PrUiFlag_Transparent;
    bool clicked = false;
    f.build = [&] {
        under = f.box(f.root, 0, 0, 200, 200, PrUiFlag_Pressable);
        PrLayoutNode cover = f.box(f.root, 0, 0, 200, 200, overlay);
        f.box(cover, 0, 0, 100, 100);
        clicked = prUiClicked(f.ui, under, 0) || clicked;
    };
    f.frame();
    f.press(150, 150);
    f.frame();
    CHECK(clicked);
    // The cover's child still hides the node under it.
    clicked = false;
    f.press(50, 50);
    f.frame();
    CHECK_FALSE(clicked);
    overlay = PrUiFlag_SubtreeTransparent;
    f.frame();
    f.press(50, 50);
    f.frame();
    CHECK(clicked);
}

TEST_CASE("the node at a point is the one that the pointer goes to, through transparent nodes and the overlay") {
    UiFixture f;
    PrLayoutNode under = kPrLayoutNodeNone;
    PrLayoutNode child = kPrLayoutNodeNone;
    PrLayoutNode floating = kPrLayoutNodeNone;
    f.build = [&] {
        under = f.box(f.root, 0, 0, 200, 200, PrUiFlag_Pressable);
        PrLayoutNode cover = f.box(f.root, 0, 0, 200, 200, PrUiFlag_Transparent);
        child = f.box(cover, 0, 0, 100, 100);
        floating = f.box(prUiOverlay(f.ui), 150, 0, 50, 50);
    };
    f.frame();
    f.frame();
    CHECK(prUiNodeAt(f.ui, kPrUiViewportMain, PrVec2{150, 150}) == under);
    CHECK(prUiNodeAt(f.ui, kPrUiViewportMain, PrVec2{50, 50}) == child);
    CHECK(prUiNodeAt(f.ui, kPrUiViewportMain, PrVec2{175, 25}) == floating);
    CHECK(prUiNodeAt(f.ui, kPrUiViewportMain, PrVec2{500, 500}) == f.root);
}

TEST_CASE("a press keeps the pointer captured outside its node, and a release outside clicks nothing") {
    UiFixture f;
    PrLayoutNode button = kPrLayoutNodeNone;
    bool clicked = false;
    PrUiDrag drag{};
    bool dragging = false;
    f.build = [&] {
        button = f.box(f.root, 10, 10, 100, 40, PrUiFlag_Pressable);
        clicked = clicked || prUiClicked(f.ui, button, 0);
        dragging = prUiDrag(f.ui, button, 0, 5, &drag);
    };
    f.frame();
    f.down(20, 20);
    f.frame();
    CHECK(prUiIsPressed(f.ui, button, 0));
    f.move(22, 21);
    f.frame();
    CHECK(dragging);
    CHECK_FALSE(drag.moved);
    CHECK(drag.delta.x == 2.0f);
    f.move(300, 300);
    f.frame();
    CHECK(prUiIsPressed(f.ui, button, 0));
    CHECK(drag.moved);
    CHECK(drag.position.x == 300.0f);
    f.up(300, 300);
    f.frame(1000.0 / 60, 1);
    CHECK(dragging);
    CHECK(drag.released);
    CHECK_FALSE(clicked);
    CHECK_FALSE(prUiIsPressed(f.ui, button, 0));
}

TEST_CASE("a drag's velocity measures its pointer's recent motion, which a flick keeps and a rest ends") {
    UiFixture f;
    PrLayoutNode handle = kPrLayoutNodeNone;
    PrUiDrag drag{};
    f.build = [&] {
        handle = f.box(f.root, 10, 10, 100, 40, PrUiFlag_Pressable);
        prUiDrag(f.ui, handle, 0, 0, &drag);
    };
    f.frame();
    // From the press, 40 px in 20 ms.
    f.down(20, 20);
    f.frame(10);
    f.move(40, 20);
    f.frame(10);
    f.move(60, 20);
    f.frame(10);
    CHECK(drag.velocity.x == doctest::Approx(2));
    CHECK(drag.velocity.y == 0.0f);
    // A point older than 100 ms leaves the measure: after a rest, from 80 to 120 in 10 ms.
    f.frame(200);
    f.move(80, 20);
    f.frame(10);
    CHECK(drag.velocity.x == 0.0f);
    f.move(120, 20);
    f.frame(10);
    CHECK(drag.velocity.x == doctest::Approx(4));
    // A release as the pointer moves keeps its speed: from (80, 20) to (120, 40) in 20 ms.
    f.move(120, 40);
    f.up(120, 40);
    f.frame(10, 1);
    CHECK(drag.released);
    CHECK(drag.velocity.x == doctest::Approx(2));
    CHECK(drag.velocity.y == doctest::Approx(1));

    // A pointer that rests before it lets go has none.
    f.down(20, 20);
    f.frame(10);
    f.move(60, 20);
    f.frame(150);
    f.up(60, 20);
    f.frame(10, 1);
    CHECK(drag.released);
    CHECK(drag.velocity.x == 0.0f);
}

TEST_CASE("a captured node that leaves the tree, or is disabled, releases the capture") {
    UiFixture f;
    bool shown = true;
    PrUiFlags flags = PrUiFlag_Pressable;
    PrLayoutNode button = kPrLayoutNodeNone;
    f.build = [&] {
        if (shown)
            button = f.box(f.root, 10, 10, 100, 40, flags);
    };
    f.frame();
    f.down(20, 20);
    f.frame();
    CHECK(prUiIsPressed(f.ui, button, 0));
    flags = PrUiFlag_Pressable | PrUiFlag_Disabled;
    f.frame();
    CHECK_FALSE(prUiIsPressed(f.ui, button, 0));
    f.up(20, 20);
    flags = PrUiFlag_Pressable;
    f.frame();
    f.down(20, 20);
    f.frame();
    CHECK(prUiIsPressed(f.ui, button, 0));
    shown = false;
    f.frame();
    CHECK_FALSE(prUiIsPressed(f.ui, button, 0));
}

TEST_CASE("a disabled container disables what is created under it, through nodes that take no input") {
    UiFixture f;
    bool disabled = true;
    bool activated = false;
    bool seenDisabled = false;
    PrLayoutNode button = kPrLayoutNodeNone;
    f.build = [&] {
        PrLayoutNode panel = f.box(f.root, 0, 0, 200, 100, disabled ? PrUiFlag_Disabled : PrUiFlags(0));
        PrLayoutNode row = f.box(panel, 0, 0, 200, 50);
        button = f.box(row, 10, 10, 100, 30, PrUiFlag_Pressable | PrUiFlag_Focusable);
        activated = activated || prUiActivated(f.ui, button);
        seenDisabled = prUiIsDisabled(f.ui, button);
    };
    f.frame();
    CHECK(seenDisabled);
    CHECK((prUiFlags(f.ui, button) & PrUiFlag_Disabled) != 0);
    f.press(20, 20);
    f.frame();
    CHECK_FALSE(activated);
    CHECK(prUiFocus(f.ui) == kPrLayoutNodeNone);
    disabled = false;
    f.frame();
    CHECK_FALSE(seenDisabled);
    f.press(20, 20);
    f.frame();
    CHECK(activated);
}

TEST_CASE("a node finds the context of the nearest node it was created under, by owner and key") {
    UiFixture f;
    static const char owner = 0;
    static const char other = 0;
    int nearest = 0;
    int outer = 0;
    PrLayoutNode found = kPrLayoutNodeNone;
    bool missing = false;
    f.build = [&] {
        PrLayoutNode strip = f.box(f.root, 0, 0, 200, 100);
        *static_cast<int*>(prUiProvide(f.ui, strip, &owner, 1, sizeof(int))) = 7;
        *static_cast<int*>(prUiProvide(f.ui, strip, &owner, 2, sizeof(int))) = 9;
        PrLayoutNode group = f.box(strip, 0, 0, 200, 50);
        *static_cast<int*>(prUiProvide(f.ui, group, &owner, 1, sizeof(int))) = 3;
        PrLayoutNode item = f.box(group, 0, 0, 50, 50);
        nearest = *static_cast<int*>(prUiContext(f.ui, item, &owner, 1, &found));
        outer = *static_cast<int*>(prUiContext(f.ui, item, &owner, 2, nullptr));
        missing = prUiContext(f.ui, item, &other, 1, nullptr) == nullptr;
    };
    f.frame();
    CHECK(nearest == 3);
    CHECK(outer == 9);
    CHECK(missing);
    CHECK(found != kPrLayoutNodeNone);
}

TEST_CASE("a portal's content finds the contexts of its owner, as if it were created under it") {
    UiFixture f;
    static const char owner = 0;
    int seen = 0;
    PrLayoutNode found = kPrLayoutNodeNone;
    PrLayoutNode strip = kPrLayoutNodeNone;
    bool unowned = false;
    f.build = [&] {
        strip = f.box(f.root, 0, 0, 200, 100);
        *static_cast<int*>(prUiProvide(f.ui, strip, &owner, 1, sizeof(int))) = 7;
        PrLayoutNode trigger = f.box(strip, 0, 0, 50, 20);
        PrUiPortalDesc popup{.kind = PrUiPortalKind_Popup, .placement = {.anchor = PrRect{0, 0, 50, 20}}, .owner = trigger};
        PrLayoutNode portal = prUiPortal(f.ui, prHashString("menu", 0), &popup, 0);
        PrLayoutNode item = f.block(portal, 50, 20, 0);
        seen = *static_cast<int*>(prUiContext(f.ui, item, &owner, 1, &found));
        // A portal that no node owns sees only what is provided within it.
        PrUiPortalDesc loose{.kind = PrUiPortalKind_Popup, .placement = {.anchor = PrRect{0, 0, 50, 20}}};
        PrLayoutNode other = prUiPortal(f.ui, prHashString("menu", 1), &loose, 0);
        unowned = prUiContext(f.ui, f.block(other, 50, 20, 0), &owner, 1, nullptr) == nullptr;
    };
    f.frame();
    CHECK(seen == 7);
    CHECK(found == strip);
    CHECK(unowned);
}

TEST_CASE("a signal is asked of the node it was given to, under its owner, in the round that gave it") {
    UiFixture f;
    static const char owner = 0;
    static const char other = 0;
    bool signal = true;
    PrLayoutNode node = kPrLayoutNodeNone;
    bool seen = false;
    bool seenOther = false;
    f.build = [&] {
        node = f.box(f.root, 0, 0, 50, 50);
        if (signal)
            prUiSignal(f.ui, node, &owner, 1u << 2);
        seen = prUiSignaled(f.ui, node, &owner, 1u << 2);
        seenOther = prUiSignaled(f.ui, node, &other, 1u << 2) || prUiSignaled(f.ui, node, &owner, 1u << 1);
    };
    f.frame();
    CHECK(seen);
    CHECK_FALSE(seenOther);
    signal = false;
    f.frame();
    CHECK_FALSE(seen);
}

TEST_CASE("a click reports the modifiers its press was made with") {
    UiFixture f;
    PrAppModifierFlags seen = 0;
    f.build = [&] {
        PrLayoutNode node = f.box(f.root, 0, 0, 50, 50, PrUiFlag_Pressable);
        if (prUiClicked(f.ui, node, 0))
            seen = prUiPressModifiers(f.ui, 0);
    };
    f.frame();
    f.push(PrAppEvent{
        .kind = PrAppEventKind_PointerDown,
        .modifiers = PrAppModifierFlag_Shift,
        .pointer = {.position = PrVec2{10, 10}},
    });
    f.push(PrAppEvent{
        .kind = PrAppEventKind_PointerUp,
        .modifiers = PrAppModifierFlag_Shift,
        .pointer = {.position = PrVec2{10, 10}},
    });
    f.frame();
    CHECK(seen == PrAppModifierFlag_Shift);
}

TEST_CASE("the held modifiers follow the flags of pointer events and the press and release of a modifier key") {
    UiFixture f;
    PrAppModifierFlags seen = 0;
    f.build = [&] { seen = prUiModifiers(f.ui); };
    f.frame();
    CHECK(seen == 0);
    // A platform may report the press of Shift itself without the flag. Shift is still held. Caps Lock is not a
    // modifier.
    f.push(PrAppEvent{.kind = PrAppEventKind_KeyDown, .keyboard = {.key = PrAppKey_Shift}});
    f.frame();
    CHECK(seen == PrAppModifierFlag_Shift);
    f.push(PrAppEvent{
        .kind = PrAppEventKind_PointerMove,
        .modifiers = PrAppModifierFlag_Shift | PrAppModifierFlag_Control | PrAppModifierFlag_CapsLock,
        .pointer = {.position = PrVec2{10, 10}},
    });
    f.frame();
    CHECK(seen == (PrAppModifierFlag_Shift | PrAppModifierFlag_Control));
    f.push(PrAppEvent{
        .kind = PrAppEventKind_KeyUp,
        .modifiers = PrAppModifierFlag_Shift | PrAppModifierFlag_Control,
        .keyboard = {.key = PrAppKey_Shift},
    });
    f.frame();
    CHECK(seen == PrAppModifierFlag_Control);
}

TEST_CASE("a multi-click that the application reports counts on the node that it began on") {
    UiFixture f;
    f.build = [&] {
        f.box(f.root, 0, 0, 50, 50, PrUiFlag_Pressable);
        f.box(f.root, 100, 0, 50, 50, PrUiFlag_Pressable);
    };
    f.frame();
    f.press(10, 10);
    f.frame();
    CHECK(prUiPressCount(f.ui, 0) == 1);
    f.press(11, 10, 0, 2);
    f.frame();
    CHECK(prUiPressCount(f.ui, 0) == 2);
    f.press(11, 11, 0, 3);
    f.frame();
    CHECK(prUiPressCount(f.ui, 0) == 3);
    // Another node starts a new sequence, whatever the application counted.
    f.press(110, 10, 0, 4);
    f.frame();
    CHECK(prUiPressCount(f.ui, 0) == 1);
}

TEST_CASE("a press outside a node is reported to it, over another node or none") {
    UiFixture f;
    PrLayoutNode menu = kPrLayoutNodeNone;
    bool outside = false;
    f.build = [&] {
        menu = f.box(f.root, 10, 10, 100, 100, PrUiFlag_Pressable);
        f.box(menu, 10, 10, 20, 20, PrUiFlag_Pressable);
        f.box(f.root, 300, 300, 50, 50, PrUiFlag_Pressable);
        outside = outside || prUiPressedOutside(f.ui, menu, 0);
    };
    f.frame();
    f.press(25, 25);
    f.frame();
    CHECK_FALSE(outside);
    f.press(310, 310);
    f.frame();
    CHECK(outside);
}

TEST_CASE("hover covers a node's descendants and counts the seconds it lasts") {
    UiFixture f;
    PrLayoutNode panel = kPrLayoutNodeNone;
    PrLayoutNode child = kPrLayoutNodeNone;
    f.build = [&] {
        panel = f.box(f.root, 0, 0, 400, 400);
        child = f.box(panel, 10, 10, 50, 50);
    };
    f.frame();
    f.move(100, 100);
    f.frame(500);
    CHECK(prUiIsHovered(f.ui, panel));
    CHECK_FALSE(prUiIsHovered(f.ui, child));
    f.frame(500);
    CHECK(prUiHoverMilliseconds(f.ui, panel) == doctest::Approx(500));
    // Moving onto the child keeps the panel hovered.
    f.move(20, 20);
    f.frame(500);
    CHECK(prUiIsHovered(f.ui, child));
    CHECK(prUiHoverMilliseconds(f.ui, panel) == doctest::Approx(1000));
    CHECK(prUiHoverMilliseconds(f.ui, child) == doctest::Approx(0.0));
}

TEST_CASE("the pointer aims at a target while it moves within the triangle from where it left a node") {
    UiFixture f;
    PrLayoutNode from = kPrLayoutNodeNone;
    bool aims = false;
    f.build = [&] {
        // An item, the item below it, and the submenu that opens beside the first.
        from = f.box(f.root, 0, 0, 100, 20);
        f.box(f.root, 0, 20, 100, 20);
        PrLayoutNode target = f.box(f.root, 110, 0, 100, 200);
        aims = prUiPointerAims(f.ui, from, target, 200);
    };
    f.frame();
    f.move(90, 10);
    f.frame();
    CHECK(!aims);
    // Down and across, over the item below, the pointer heads for the submenu.
    f.move(99, 25);
    f.frame(100);
    CHECK(aims);
    f.move(104, 40);
    f.frame(100);
    CHECK(aims);
    // A rest ends the travel, at the frame that the wait asked for, and it does not start again until the pointer comes
    // back over the item.
    CHECK(prUiOutput(f.ui).frameTime == f.now() + 200);
    f.frame(200);
    CHECK(!aims);
    f.move(105, 45);
    f.frame(50);
    CHECK(!aims);
    // Straight down from the item strays from the triangle.
    f.move(50, 10);
    f.frame();
    f.move(50, 30);
    f.frame(50);
    CHECK(!aims);
    f.move(99, 25);
    f.frame(50);
    CHECK(!aims);
    // The travel ends as the pointer reaches the submenu.
    f.move(90, 10);
    f.frame();
    f.move(105, 20);
    f.frame(50);
    CHECK(aims);
    f.move(120, 30);
    f.frame(50);
    CHECK(!aims);
}

TEST_CASE("a node is entered in the round that the pointer comes over it from outside, and not while it rests") {
    UiFixture f;
    PrLayoutNode panel = kPrLayoutNodeNone;
    PrLayoutNode child = kPrLayoutNodeNone;
    f.build = [&] {
        panel = f.box(f.root, 0, 0, 400, 400);
        child = f.box(panel, 10, 10, 50, 50);
    };
    f.frame();
    f.move(100, 100);
    f.frame(1000.0 / 60, 1);
    CHECK(prUiIsEntered(f.ui, panel));
    CHECK_FALSE(prUiIsEntered(f.ui, child));
    f.move(110, 110);
    f.frame(1000.0 / 60, 1);
    CHECK_FALSE(prUiIsEntered(f.ui, panel));
    // Moving onto the child enters the child, and the panel that holds it stays hovered.
    f.move(20, 20);
    f.frame(1000.0 / 60, 1);
    CHECK(prUiIsEntered(f.ui, child));
    CHECK_FALSE(prUiIsEntered(f.ui, panel));
    f.move(600, 500);
    f.frame(1000.0 / 60, 1);
    f.move(20, 20);
    f.frame(1000.0 / 60, 1);
    CHECK(prUiIsEntered(f.ui, panel));
}

TEST_CASE("a step finds the next, previous, first or last node of a scope that takes its flags, wrapping if asked") {
    UiFixture f;
    PrLayoutNode scope = kPrLayoutNodeNone;
    PrLayoutNode nodes[3] = {};
    PrLayoutNode pressable = kPrLayoutNodeNone;
    f.build = [&] {
        f.box(f.root, 0, 300, 10, 10, PrUiFlag_Focusable);
        scope = f.box(f.root, 0, 0, 400, 200);
        nodes[0] = f.box(scope, 0, 0, 10, 10, PrUiFlag_Focusable);
        PrLayoutNode plain = f.box(scope, 0, 20, 100, 100);
        nodes[1] = f.box(plain, 0, 0, 10, 10, PrUiFlag_Focusable);
        nodes[2] = f.box(scope, 0, 140, 10, 10, PrUiFlag_Focusable);
        pressable = f.box(scope, 0, 160, 10, 10, PrUiFlag_Pressable);
        f.box(scope, 0, 180, 10, 10, PrUiFlag_Pressable | PrUiFlag_Disabled);
    };
    f.frame();
    f.frame();
    CHECK(prUiFind(f.ui, nodes[0], scope, PrUiStep_Next, PrUiFlag_Focusable, false) == nodes[1]);
    CHECK(prUiFind(f.ui, nodes[1], scope, PrUiStep_Previous, PrUiFlag_Focusable, false) == nodes[0]);
    CHECK(prUiFind(f.ui, nodes[2], scope, PrUiStep_Next, PrUiFlag_Focusable, false) == kPrLayoutNodeNone);
    CHECK(prUiFind(f.ui, nodes[2], scope, PrUiStep_Next, PrUiFlag_Focusable, true) == nodes[0]);
    CHECK(prUiFind(f.ui, nodes[0], scope, PrUiStep_Previous, PrUiFlag_Focusable, false) == kPrLayoutNodeNone);
    CHECK(prUiFind(f.ui, nodes[0], scope, PrUiStep_Previous, PrUiFlag_Focusable, true) == nodes[2]);
    CHECK(prUiFind(f.ui, nodes[1], scope, PrUiStep_First, PrUiFlag_Focusable, false) == nodes[0]);
    CHECK(prUiFind(f.ui, nodes[1], scope, PrUiStep_Last, PrUiFlag_Focusable, false) == nodes[2]);
    // From outside the scope, the next node is the first and the previous is the last.
    CHECK(prUiFind(f.ui, kPrLayoutNodeNone, scope, PrUiStep_Next, PrUiFlag_Focusable, false) == nodes[0]);
    CHECK(prUiFind(f.ui, kPrLayoutNodeNone, scope, PrUiStep_Previous, PrUiFlag_Focusable, false) == nodes[2]);
    // A scope with one focusable node wraps to it only from outside it.
    PrLayoutNode plain = prLayoutNodeParent(f.tree, nodes[1]);
    CHECK(prUiFind(f.ui, nodes[1], plain, PrUiStep_Next, PrUiFlag_Focusable, true) == kPrLayoutNodeNone);
    // A step finds the nodes that take any of its flags, and are enabled, so the pressable node is the only one.
    CHECK(prUiFind(f.ui, kPrLayoutNodeNone, scope, PrUiStep_First, PrUiFlag_Pressable, false) == pressable);
    CHECK(prUiFind(f.ui, kPrLayoutNodeNone, scope, PrUiStep_Last, PrUiFlag_Pressable, false) == pressable);
    CHECK(prUiFind(f.ui, pressable, scope, PrUiStep_Next, PrUiFlag_Pressable, true) == kPrLayoutNodeNone);
}

TEST_CASE("a focus move that reaches nothing leaves focus where it is") {
    UiFixture f;
    PrLayoutNode scope = kPrLayoutNodeNone;
    PrLayoutNode nodes[2] = {};
    PrUiStep step = PrUiStep_First;
    bool move = false;
    f.build = [&] {
        scope = f.box(f.root, 0, 0, 400, 200);
        nodes[0] = f.box(scope, 0, 0, 10, 10, PrUiFlag_Focusable);
        nodes[1] = f.box(scope, 0, 20, 10, 10, PrUiFlag_Focusable);
        // The step reads the committed tree's flags, which hold for the nodes that the round has made again.
        if (move)
            prUiFocusMove(f.ui, scope, step, false);
        move = false;
    };
    f.frame();
    move = true;
    step = PrUiStep_Last;
    f.frame();
    CHECK(prUiFocus(f.ui) == nodes[1]);
    move = true;
    step = PrUiStep_Next;
    f.frame();
    CHECK(prUiFocus(f.ui) == nodes[1]);
}

TEST_CASE("the cursor is the request nearest the pointer's node") {
    UiFixture f;
    f.build = [&] {
        PrLayoutNode panel = f.box(f.root, 0, 0, 400, 400);
        prUiSetCursor(f.ui, panel, PrAppCursor_Crosshair);
        PrLayoutNode field = f.box(panel, 10, 10, 50, 50);
        prUiSetCursor(f.ui, field, PrAppCursor_Text);
        f.box(panel, 100, 100, 50, 50);
    };
    f.frame();
    f.move(20, 20);
    f.frame();
    CHECK(prUiOutput(f.ui).cursor == PrAppCursor_Text);
    f.move(120, 120);
    f.frame();
    CHECK(prUiOutput(f.ui).cursor == PrAppCursor_Crosshair);
    f.move(600, 500);
    f.frame();
    CHECK(prUiOutput(f.ui).cursor == PrAppCursor_Arrow);
}

TEST_CASE("a press in a press-focus region focuses the region unless a focusable node inside takes the press, and Tab "
        "skips the region") {
    UiFixture f;
    PrLayoutNode region = kPrLayoutNodeNone;
    PrLayoutNode field = kPrLayoutNodeNone;
    PrLayoutNode other = kPrLayoutNodeNone;
    f.build = [&] {
        // A region with a field in it, and a field outside it.
        region = f.box(f.root, 0, 0, 200, 200, PrUiFlag_PressFocus);
        field = f.box(region, 10, 10, 100, 40, PrUiFlag_Focusable | PrUiFlag_Pressable);
        other = f.box(f.root, 300, 0, 100, 40, PrUiFlag_Focusable | PrUiFlag_Pressable);
    };
    f.frame();
    // A press on the empty space of the region focuses the region. A press on its field focuses the field.
    f.press(150, 150);
    f.frame();
    CHECK(prUiFocus(f.ui) == region);
    f.press(20, 20);
    f.frame();
    CHECK(prUiFocus(f.ui) == field);
    // Tab steps between the fields and passes the region by.
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == other);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == field);
    // A request focuses the region, and a press outside it clears focus.
    prUiSetFocus(f.ui, region);
    f.frame();
    CHECK(prUiFocus(f.ui) == region);
    f.press(500, 500);
    f.frame();
    CHECK(prUiFocus(f.ui) == kPrLayoutNodeNone);
}

TEST_CASE("a primary press focuses the innermost focusable node, and Tab steps through the tree's order") {
    UiFixture f;
    Array<PrLayoutNode> fields;
    bool disableSecond = false;
    f.build = [&] {
        fields.clear();
        for (uint32_t i = 0; i < 3; ++i) {
            PrUiFlags flags = PrUiFlag_Focusable | PrUiFlag_Pressable;
            if (i == 1 && disableSecond)
                flags |= PrUiFlag_Disabled;
            fields.push(f.box(f.root, 10, 10 + 50 * float(i), 100, 40, flags));
        }
    };
    f.frame();
    f.press(20, 20);
    f.frame();
    CHECK(prUiFocus(f.ui) == fields[0]);
    CHECK_FALSE(prUiIsFocusVisible(f.ui, prUiFocus(f.ui)));
    // A modifier key alone does not show the focus.
    f.key(PrAppKey_Shift, PrAppModifierFlag_Shift);
    f.frame();
    CHECK_FALSE(prUiIsFocusVisible(f.ui, prUiFocus(f.ui)));
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == fields[1]);
    CHECK(prUiIsFocusVisible(f.ui, prUiFocus(f.ui)));
    f.key(PrAppKey_Tab);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == fields[0]);
    f.key(PrAppKey_Tab, PrAppModifierFlag_Shift);
    f.frame();
    CHECK(prUiFocus(f.ui) == fields[2]);
    disableSecond = true;
    f.frame();
    f.key(PrAppKey_Tab);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == fields[2]);
    // A press over nothing focusable clears focus.
    f.press(500, 500);
    f.frame();
    CHECK(prUiFocus(f.ui) == kPrLayoutNodeNone);
}

TEST_CASE("traversal wraps within the innermost focus scope") {
    UiFixture f;
    PrLayoutNode outer = kPrLayoutNodeNone;
    Array<PrLayoutNode> inside;
    f.build = [&] {
        outer = f.box(f.root, 0, 0, 50, 50, PrUiFlag_Focusable | PrUiFlag_Pressable);
        PrLayoutNode dialog = f.box(f.root, 100, 100, 300, 300, PrUiFlag_FocusScope);
        inside.clear();
        inside.push(f.box(dialog, 10, 10, 50, 50, PrUiFlag_Focusable | PrUiFlag_Pressable));
        inside.push(f.box(dialog, 10, 100, 50, 50, PrUiFlag_Focusable | PrUiFlag_Pressable));
    };
    f.frame();
    f.press(120, 120);
    f.frame();
    CHECK(prUiFocus(f.ui) == inside[0]);
    f.key(PrAppKey_Tab);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == inside[0]);
}

TEST_CASE("a key press goes to the nearest claim on the focused node's ancestors, and to the root's with no focus") {
    UiFixture f;
    PrLayoutNode panel = kPrLayoutNodeNone;
    PrLayoutNode field = kPrLayoutNodeNone;
    Array<String> seen;
    f.build = [&] {
        panel = f.box(f.root, 0, 0, 400, 400);
        field = f.box(panel, 10, 10, 100, 40, PrUiFlag_Focusable | PrUiFlag_Pressable);
        if (prUiKeyPressed(f.ui, field, PrAppKey_Escape, 0))
            seen.push("field escape");
        if (prUiKeyPressed(f.ui, panel, PrAppKey_Escape, 0))
            seen.push("panel escape");
        if (prUiKeyPressed(f.ui, panel, 'F', PrAppModifierFlag_Super))
            seen.push("panel find");
        if (prUiKeyPressed(f.ui, f.root, 'S', PrAppModifierFlag_Super))
            seen.push("root save");
    };
    f.frame();
    f.key('S', PrAppModifierFlag_Super);
    f.frame();
    CHECK(seen == Array<String>({"root save"}));
    f.press(20, 20);
    f.key(PrAppKey_Escape);
    f.key('F', PrAppModifierFlag_Super);
    f.key('S', PrAppModifierFlag_Super);
    f.key('F', PrAppModifierFlag_Super | PrAppModifierFlag_Shift);
    f.frame(1000.0 / 60, 16);
    CHECK(seen == Array<String>({"root save", "field escape", "panel find", "root save"}));
}

TEST_CASE("the output goes back while a press of the back key would reach a claim") {
    UiFixture f;
    PrLayoutNode field = kPrLayoutNodeNone;
    bool onPage = true;
    bool dialog = false;
    f.build = [&] {
        if (onPage && prUiKeyPressed(f.ui, f.root, PrAppKey_GoBack, 0))
            onPage = false;
        field = kPrLayoutNodeNone;
        if (dialog) {
            PrUiPortalDesc desc{.kind = PrUiPortalKind_Dialog, .modal = true};
            PrLayoutNode content = f.block(prUiPortal(f.ui, prHashString("dialog", 0), &desc, 0), 200, 100);
            field = f.box(content, 0, 0, 100, 40, PrUiFlag_Focusable | PrUiFlag_Pressable);
            if (prUiDismissed(f.ui, content, kPrLayoutNodeNone))
                dialog = false;
        }
    };
    f.frame();
    CHECK(prUiOutput(f.ui).goesBack);
    // The back key closes the dialog first, and then leaves the page.
    dialog = true;
    f.frame();
    prUiSetFocus(f.ui, field);
    f.frame();
    CHECK(prUiOutput(f.ui).goesBack);
    f.key(PrAppKey_GoBack);
    f.frame();
    CHECK(!dialog);
    CHECK(onPage);
    f.frame();
    CHECK(prUiOutput(f.ui).goesBack);
    f.key(PrAppKey_GoBack);
    f.frame();
    CHECK(!onPage);
    f.frame();
    CHECK(!prUiOutput(f.ui).goesBack);
}

TEST_CASE("a key pressed in a modal dialog reaches the claims within it, and none of what is beneath it") {
    UiFixture f;
    PrLayoutNode field = kPrLayoutNodeNone;
    bool modal = true;
    Array<String> seen;
    f.build = [&] {
        if (prUiKeyPressed(f.ui, f.root, 'S', PrAppModifierFlag_Super))
            seen.push("root save");
        if (prUiKeyPressed(f.ui, f.root, PrAppKey_Tab, 0))
            seen.push("root tab");
        PrUiPortalDesc desc{.kind = PrUiPortalKind_Dialog, .modal = modal};
        PrLayoutNode dialog = prUiPortal(f.ui, prHashString("dialog", 0), &desc, 0);
        PrLayoutNode content = f.block(dialog, 200, 100);
        if (prUiKeyPressed(f.ui, content, PrAppKey_Escape, 0))
            seen.push("dialog escape");
        field = f.box(content, 0, 0, 100, 40, PrUiFlag_Focusable | PrUiFlag_Pressable);
        f.box(content, 0, 50, 100, 40, PrUiFlag_Focusable | PrUiFlag_Pressable);
    };
    f.frame();
    f.frame();
    prUiSetFocus(f.ui, field);
    f.frame();
    f.key('S', PrAppModifierFlag_Super);
    f.key(PrAppKey_Escape);
    f.key(PrAppKey_Tab);
    f.frame(1000.0 / 60, 16);
    // Tab, which nothing inside the dialog claims, moves focus within the dialog.
    CHECK(seen == Array<String>({"dialog escape"}));
    CHECK(prUiFocus(f.ui) != field);
    // A non-modal dialog lets keys that it does not claim reach the nodes beneath it.
    modal = false;
    f.frame();
    prUiSetFocus(f.ui, field);
    f.frame();
    f.key('S', PrAppModifierFlag_Super);
    f.frame(1000.0 / 60, 16);
    CHECK(seen == Array<String>({"dialog escape", "root save"}));
}

TEST_CASE("the repeats of a held key route to the claim that took the press, and report that they are repeats") {
    UiFixture f;
    PrLayoutNode panel = kPrLayoutNodeNone;
    Array<String> seen;
    f.build = [&] {
        panel = f.box(f.root, 0, 0, 400, 400, PrUiFlag_Focusable | PrUiFlag_Pressable);
        if (prUiKeyPressed(f.ui, panel, PrAppKey_Right, 0))
            seen.push(prUiKeyRepeated(f.ui) ? "repeat" : "press");
        if (prUiKeyPressed(f.ui, f.root, PrAppKey_Right, 0))
            seen.push("root");
    };
    f.frame();
    f.press(20, 20);
    f.push(PrAppEvent{.kind = PrAppEventKind_KeyDown, .keyboard = {.key = PrAppKey_Right}});
    f.push(PrAppEvent{.kind = PrAppEventKind_KeyDown, .keyboard = {.key = PrAppKey_Right, .repeat = true}});
    f.push(PrAppEvent{.kind = PrAppEventKind_KeyUp, .keyboard = {.key = PrAppKey_Right}});
    f.frame(1000.0 / 60, 16);
    // The repeat goes to the claim that took the press, and to no claim further out.
    CHECK(seen == Array<String>({"press", "repeat"}));
}

TEST_CASE("caps lock takes no part in routing a key press to claims, focus traversal and activation") {
    UiFixture f;
    PrLayoutNode first = kPrLayoutNodeNone;
    PrLayoutNode second = kPrLayoutNodeNone;
    Array<String> seen;
    f.build = [&] {
        first = f.box(f.root, 10, 10, 100, 40, PrUiFlag_Focusable | PrUiFlag_Pressable);
        second = f.box(f.root, 10, 60, 100, 40, PrUiFlag_Focusable | PrUiFlag_Pressable);
        if (prUiKeyPressed(f.ui, f.root, PrAppKey_Enter, PrAppModifierFlag_Shift))
            seen.push("shift enter");
        if (prUiActivated(f.ui, second))
            seen.push("second activated");
    };
    f.frame();
    f.press(20, 20);
    f.frame();
    f.key(PrAppKey_Enter, PrAppModifierFlag_Shift | PrAppModifierFlag_CapsLock);
    f.key(PrAppKey_Tab, PrAppModifierFlag_CapsLock);
    f.frame();
    CHECK(prUiFocus(f.ui) == second);
    f.key(PrAppKey_Enter, PrAppModifierFlag_CapsLock);
    f.frame();
    CHECK(seen == Array<String>({"shift enter", "second activated"}));
}

TEST_CASE("a captured key goes to the outermost capture on the focus path, ahead of every claim") {
    UiFixture f;
    PrLayoutNode panel = kPrLayoutNodeNone;
    PrLayoutNode field = kPrLayoutNodeNone;
    Array<String> seen;
    f.build = [&] {
        panel = f.box(f.root, 0, 0, 400, 400);
        field = f.box(panel, 10, 10, 100, 40, PrUiFlag_Focusable | PrUiFlag_Pressable);
        if (prUiKeyPressed(f.ui, field, PrAppKey_Backspace, PrAppModifierFlag_Super))
            seen.push("field claim");
        if (prUiKeyCaptured(f.ui, panel, PrAppKey_Backspace, PrAppModifierFlag_Super))
            seen.push("panel capture");
        if (prUiKeyCaptured(f.ui, f.root, PrAppKey_Backspace, PrAppModifierFlag_Super))
            seen.push("root capture");
        if (prUiKeyCaptured(f.ui, panel, PrAppKey_Enter, PrAppModifierFlag_Super))
            seen.push("panel enter");
        if (prUiKeyPressed(f.ui, panel, PrAppKey_Enter, PrAppModifierFlag_Super))
            seen.push("panel enter claim");
    };
    f.frame();
    f.press(20, 20);
    f.key(PrAppKey_Backspace, PrAppModifierFlag_Super);
    f.key(PrAppKey_Enter, PrAppModifierFlag_Super);
    f.frame(1000.0 / 60, 8);
    CHECK(seen == Array<String>({"root capture", "panel enter"}));
    // With no focus, only the root's captures and claims are on the path.
    seen.clear();
    f.press(390, 390);
    f.key(PrAppKey_Enter, PrAppModifierFlag_Super);
    f.key(PrAppKey_Backspace, PrAppModifierFlag_Super);
    f.frame(1000.0 / 60, 8);
    CHECK(seen == Array<String>({"root capture"}));
}

TEST_CASE("a press within a node that keeps focus leaves focus where it is, and Tab still reaches the node") {
    UiFixture f;
    PrLayoutNode field = kPrLayoutNodeNone;
    PrLayoutNode button = kPrLayoutNodeNone;
    PrLayoutNode inner = kPrLayoutNodeNone;
    uint32_t clicks = 0;
    f.build = [&] {
        field = f.box(f.root, 10, 10, 100, 40, PrUiFlag_Focusable | PrUiFlag_Pressable);
        button = f.box(f.root, 200, 10, 40, 40, PrUiFlag_Focusable | PrUiFlag_Pressable | PrUiFlag_KeepsFocus);
        clicks += prUiClicked(f.ui, button, 0) ? 1 : 0;
        // A list that keeps focus, as a combobox's does, with an option that takes none, a disabled one, and a node
        // that takes focus of its own.
        PrLayoutNode list = f.box(f.root, 10, 100, 100, 120, PrUiFlag_KeepsFocus);
        f.box(list, 0, 0, 100, 30, PrUiFlag_Pressable);
        f.box(list, 0, 30, 100, 30, PrUiFlag_Pressable | PrUiFlag_Disabled);
        inner = f.box(list, 0, 60, 100, 30, PrUiFlag_Focusable);
    };
    f.frame();
    f.press(20, 20);
    f.frame();
    CHECK(prUiIsFocused(f.ui, field));
    f.press(210, 20);
    f.frame();
    CHECK(clicks == 1);
    CHECK(prUiIsFocused(f.ui, field));
    f.press(20, 110);
    f.frame();
    CHECK(prUiIsFocused(f.ui, field));
    f.press(20, 140);
    f.frame();
    CHECK(prUiIsFocused(f.ui, field));
    f.press(20, 170);
    f.frame();
    CHECK(prUiIsFocused(f.ui, inner));
    prUiSetFocus(f.ui, field);
    f.frame();
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiIsFocused(f.ui, button));
}

TEST_CASE("Enter and Space activate the focused pressable node, and text goes to the focused node") {
    UiFixture f;
    PrLayoutNode button = kPrLayoutNodeNone;
    uint32_t activations = 0;
    String typed;
    f.build = [&] {
        button = f.box(f.root, 10, 10, 100, 40, PrUiFlag_Focusable | PrUiFlag_Pressable);
        activations += prUiActivated(f.ui, button) ? 1 : 0;
        PrUiEvents events = prUiEvents(f.ui, button);
        for (uint32_t i = 0; i < events.count; ++i) {
            if (events.events[i].kind == PrAppEventKind_Text)
                typed.append(events.events[i].input.text);
        }
    };
    f.frame();
    f.press(20, 20);
    f.frame();
    CHECK(activations == 1);
    f.key(PrAppKey_Enter);
    f.key(' ');
    f.text("hé");
    f.text("llo");
    f.frame(1000.0 / 60, 8);
    CHECK(activations == 3);
    CHECK(typed == "héllo");
}

TEST_CASE("an activation marked in one round is seen in the next") {
    UiFixture f;
    PrLayoutNode node = kPrLayoutNodeNone;
    bool mark = false;
    uint32_t seen = 0;
    f.build = [&] {
        node = f.box(f.root, 0, 0, 10, 10, PrUiFlag_Pressable);
        seen += prUiActivated(f.ui, node) ? 1 : 0;
        if (mark) {
            prUiActivate(f.ui, node);
            mark = false;
        }
    };
    f.frame();
    mark = true;
    f.frame(1000.0 / 60, 1);
    CHECK(seen == 0);
    CHECK(prUiOutput(f.ui).wantsFrame);
    f.frame(1000.0 / 60, 1);
    CHECK(seen == 1);
    // The round that shows what the activation produced is still to run.
    CHECK(prUiOutput(f.ui).wantsFrame);
    f.frame(1000.0 / 60, 1);
    CHECK(seen == 1);
    CHECK_FALSE(prUiOutput(f.ui).wantsFrame);
}

TEST_CASE("the wheel scrolls the innermost scroll container, and what it cannot take passes outward") {
    UiFixture f;
    PrLayoutNode outer = kPrLayoutNodeNone;
    PrLayoutNode inner = kPrLayoutNodeNone;
    f.build = [&] {
        PrLayoutNode outerContent = kPrLayoutNodeNone;
        outer = f.scroller(f.root, 0, 0, 400, 400, 400, 1000, &outerContent);
        inner = f.scroller(outerContent, 10, 10, 200, 200, 200, 300);
    };
    f.frame();
    f.wheel(50, 50, 0, 60);
    f.frame();
    CHECK(prLayoutNodeScroll(f.tree, inner).y == prLayoutUnitFromPx(60).raw);
    CHECK(prLayoutNodeScroll(f.tree, outer).y == 0);
    // A later gesture: the inner container has 40 px left to scroll, and the outer container takes the other 60 px.
    f.time += 1000;
    f.wheel(50, 50, 0, 100);
    f.frame();
    CHECK(prLayoutNodeScroll(f.tree, inner).y == prLayoutUnitFromPx(100).raw);
    CHECK(prLayoutNodeScroll(f.tree, outer).y == prLayoutUnitFromPx(60).raw);
    // A scroll records nothing and lays out nothing.
    CHECK(prLayoutTreeStats(f.tree).blocksLaidOut == 0);
}

TEST_CASE("gestures keep the container that they first scrolled until a pause, and stop at its end") {
    UiFixture f;
    PrLayoutNode outer = kPrLayoutNodeNone;
    PrLayoutNode inner = kPrLayoutNodeNone;
    f.build = [&] {
        PrLayoutNode outerContent = kPrLayoutNodeNone;
        outer = f.scroller(f.root, 0, 0, 400, 400, 400, 1000, &outerContent);
        inner = f.scroller(outerContent, 10, 10, 200, 200, 200, 300);
    };
    f.frame();
    // A trackpad's flick: the inner container takes it to its end at 100, through its momentum, and the rest is lost.
    f.wheel(50, 50, 0, 0, PrAppScrollPhase_Begin);
    f.frame();
    f.wheel(50, 50, 0, 60, PrAppScrollPhase_Change);
    f.frame();
    f.wheel(50, 50, 0, 60, PrAppScrollPhase_Momentum);
    f.frame();
    CHECK(prLayoutNodeScroll(f.tree, inner).y == prLayoutUnitFromPx(100).raw);
    CHECK(prLayoutNodeScroll(f.tree, outer).y == 0);
    // A flick soon after keeps the inner container.
    f.time += 50;
    f.wheel(50, 50, 0, 0, PrAppScrollPhase_Begin);
    f.wheel(50, 50, 0, 30, PrAppScrollPhase_Change);
    f.frame();
    CHECK(prLayoutNodeScroll(f.tree, outer).y == 0);
    // Momentum that the inner container at its end cannot take keeps nothing, and a flick after a pause in moving
    // chains past it.
    for (int i = 0; i < 20; ++i) {
        f.time += 16;
        f.wheel(50, 50, 0, 20, PrAppScrollPhase_Momentum);
        f.frame();
    }
    CHECK(prLayoutNodeScroll(f.tree, outer).y == 0);
    f.time += 16;
    f.wheel(50, 50, 0, 0, PrAppScrollPhase_Begin);
    f.wheel(50, 50, 0, 30, PrAppScrollPhase_Change);
    f.frame();
    CHECK(prLayoutNodeScroll(f.tree, outer).y == prLayoutUnitFromPx(30).raw);
}

TEST_CASE("a scrollbar's thumb drags its container's content, and a press on its track moves the thumb there") {
    UiFixture f;
    f.preferences.scrollbarsTakeSpace = true;
    PrLayoutNode scroller = kPrLayoutNodeNone;
    PrLayoutNode content = kPrLayoutNodeNone;
    f.build = [&] {
        scroller = f.scroller(f.root, 0, 0, 200, 200, 200, 1000, &content);
        prUiSetFlags(f.ui, content, PrUiFlag_Pressable);
    };
    f.frame();
    auto offset = [&] { return prLayoutScrollVecToPxFloat(prLayoutNodeScroll(f.tree, scroller)).y; };
    // The vertical scrollbar runs down the right 15 px, above the horizontal one, and its thumb starts at its top. The
    // track of 181 px past its insets holds a thumb of 185 / 1000 of it, so a px of the thumb is 815 / 147.5 px of the
    // scroll range.
    f.move(192, 10);
    f.down(192, 10);
    f.move(192, 30);
    f.frame();
    CHECK(offset() == doctest::Approx(20 * 815 / (181 - 181 * 0.185)).epsilon(0.01));
    // The press on the thumb reaches nothing beneath it.
    CHECK_FALSE(prUiIsPressed(f.ui, content, 0));
    f.up(192, 30);
    f.frame();
    // Below the thumb, a press centers the thumb on the pointer, 2 px past the track's start and half the thumb's
    // length above the pointer, and the drag goes on from there.
    constexpr float kThumb = 181 * 0.185f;
    constexpr float kPerPx = 815 / (181 - kThumb);
    f.down(192, 150);
    f.frame();
    CHECK(offset() == doctest::Approx((150 - kThumb / 2 - 2) * kPerPx).epsilon(0.01));
    f.move(192, 160);
    f.up(192, 160);
    f.frame();
    CHECK(offset() == doctest::Approx((160 - kThumb / 2 - 2) * kPerPx).epsilon(0.01));
    CHECK_FALSE(prUiClicked(f.ui, content, 0));
}

TEST_CASE("the pointer on an overlay's scrollbar is over its container, and not the content beneath it") {
    UiFixture f;
    f.preferences.scrollbarsTakeSpace = false;
    PrLayoutNode scroller = kPrLayoutNodeNone;
    PrLayoutNode content = kPrLayoutNodeNone;
    f.build = [&] {
        scroller = f.scroller(f.root, 0, 0, 200, 200, 200, 1000, &content);
        prUiSetFlags(f.ui, content, PrUiFlag_Pressable);
    };
    f.frame();
    f.move(100, 100);
    f.frame();
    CHECK(prUiIsHovered(f.ui, content));
    // The vertical overlay's band is the right 12 px, over the content.
    f.move(195, 100);
    f.frame();
    CHECK_FALSE(prUiIsHovered(f.ui, content));
    CHECK(prUiIsHovered(f.ui, scroller));
    f.press(195, 100);
    f.frame();
    CHECK_FALSE(prUiClicked(f.ui, content, 0));
}

TEST_CASE("a smooth scroll eases to its target over a time that grows with its distance, and a wheel stops it") {
    UiFixture f;
    PrLayoutNode scroller = kPrLayoutNodeNone;
    f.build = [&] { scroller = f.scroller(f.root, 0, 0, 200, 200, 200, 3000); };
    f.frame();
    auto offset = [&] { return prLayoutScrollVecToPxFloat(prLayoutNodeScroll(f.tree, scroller)).y; };
    PrLayoutScrollVec target = prLayoutScrollVecFromPx(PrDVec2{0, 1000});
    double time = prLayoutSmoothScrollTime(PrLayoutScrollVec{}, target);
    CHECK(time == doctest::Approx(prF64Sqrt(1000) / 60 * 1000));
    prUiScrollTo(f.ui, scroller, target, PrUiScrollBehavior_Smooth);
    PrLayoutScrollVec aim{};
    prUiScrollTarget(f.ui, scroller, &aim);
    CHECK(aim == target);
    // Halfway through its time, `ease` has gone about 80% of the way.
    f.frame(time / 2);
    CHECK(offset() == doctest::Approx(802).epsilon(0.01));
    CHECK(prUiOutput(f.ui).wantsFrame);
    f.frame(time / 2);
    CHECK(offset() == 1000);
    f.frame();
    CHECK_FALSE(prUiOutput(f.ui).wantsFrame);
    // A wheel during a smooth scroll stops it where it is.
    prUiScrollTo(f.ui, scroller, PrLayoutScrollVec{}, PrUiScrollBehavior_Smooth);
    f.frame(100);
    float stopped = offset();
    CHECK(stopped < 1000);
    CHECK(stopped > 0);
    // The wheel comes in a frame at the same time, so the smooth scroll takes no further step first.
    f.wheel(50, 50, 0, 10);
    f.frame(0);
    CHECK(offset() == doctest::Approx(stopped + 10));
    f.frame(1000);
    CHECK(offset() == doctest::Approx(stopped + 10));
    // For a user who prefers reduced motion, it moves at once.
    f.preferences.reducedMotion = true;
    f.frame();
    prUiScrollTo(f.ui, scroller, prLayoutScrollVecFromPx(PrDVec2{0, 2000}), PrUiScrollBehavior_Smooth);
    CHECK(offset() == 2000);
}

TEST_CASE("a wheel that turns by lines scrolls smoothly by lines of the default line height, and notches add up") {
    UiFixture f;
    PrLayoutNode scroller = kPrLayoutNodeNone;
    f.build = [&] { scroller = f.scroller(f.root, 0, 0, 400, 400, 400, 1000); };
    f.frame();
    auto notch = [&](float lines) {
        f.push(PrAppEvent{
            .kind = PrAppEventKind_Scroll,
            .time = f.now(),
            .scroll = {.position = PrVec2{50, 50}, .delta = PrVec2{0, lines}, .unit = PrAppScrollUnit_Line},
        });
    };
    notch(2);
    f.frame(0);
    PrLayoutScrollVec target{};
    prUiScrollTarget(f.ui, scroller, &target);
    CHECK(target.y == prLayoutUnitFromPx(2 * kPrAppScrollLineHeight).raw);
    CHECK(prLayoutNodeScroll(f.tree, scroller).y == 0);
    // A notch while the scroll runs goes on from its target.
    f.frame(50);
    notch(1);
    f.frame(0);
    prUiScrollTarget(f.ui, scroller, &target);
    CHECK(target.y == prLayoutUnitFromPx(3 * kPrAppScrollLineHeight).raw);
    f.frame(1000);
    CHECK(prLayoutNodeScroll(f.tree, scroller).y == prLayoutUnitFromPx(3 * kPrAppScrollLineHeight).raw);
}

TEST_CASE("keys that no node claims scroll the nearest scroll container that can move their way") {
    UiFixture f;
    PrLayoutNode outer = kPrLayoutNodeNone;
    PrLayoutNode inner = kPrLayoutNodeNone;
    f.build = [&] {
        PrLayoutNode outerContent = kPrLayoutNodeNone;
        outer = f.scroller(f.root, 0, 0, 400, 400, 400, 1000, &outerContent);
        inner = f.scroller(outerContent, 10, 10, 200, 200, 200, 300);
    };
    f.frame();
    auto target = [&](PrLayoutNode node) {
        PrLayoutScrollVec at{};
        prUiScrollTarget(f.ui, node, &at);
        return prLayoutScrollVecToPxFloat(at).y;
    };
    // From the node under the pointer, Down scrolls the inner container a line, and End takes it to its end.
    f.move(50, 50);
    f.key(PrAppKey_Down);
    f.frame();
    CHECK(target(inner) == kPrAppScrollLineHeight);
    f.key(PrAppKey_End);
    f.frame();
    CHECK(target(inner) == 100);
    // The inner container at its end passes Page Down to the outer one, which pages by its scrollport less a line, and
    // a second Page Down while the first runs adds to it, as far as the end of its range at 600.
    f.key(PrAppKey_PageDown);
    f.frame();
    CHECK(target(outer) == 400 - kPrAppScrollLineHeight);
    f.key(PrAppKey_PageDown);
    f.frame();
    CHECK(target(outer) == 600);
    f.frame(2000);
    CHECK(prLayoutScrollVecToPxFloat(prLayoutNodeScroll(f.tree, outer)).y == 600);
}

TEST_CASE("a wheel node takes the deltas itself") {
    UiFixture f;
    PrVec2 panned{};
    f.build = [&] {
        PrLayoutNode canvas = f.box(f.root, 0, 0, 400, 400, PrUiFlag_Wheel);
        PrVec2 delta{};
        if (prUiWheel(f.ui, canvas, &delta)) {
            panned.x += delta.x;
            panned.y += delta.y;
        }
    };
    f.frame();
    f.wheel(50, 50, 3, 4);
    f.wheel(50, 50, 1, 1);
    f.frame();
    CHECK(panned.x == 4.0f);
    CHECK(panned.y == 5.0f);
}

TEST_CASE("state is kept while every round asks for it, by owner and key, and moves with its node") {
    UiFixture f;
    static const char kitOwner = 0;
    static const char appOwner = 0;
    Array<uint64_t> keys({1, 2});
    bool ask = true;
    Array<int*> counters;
    f.build = [&] {
        PrLayoutNode list = f.box(f.root, 0, 0, 400, 400);
        counters.clear();
        for (uint64_t key : keys) {
            PrLayoutNode row = f.box(list, 0, 0, 10, 10, 0, key);
            if (!ask)
                continue;
            int* kit = static_cast<int*>(prUiState(f.ui, row, &kitOwner, 7, sizeof(int)));
            int* app = static_cast<int*>(prUiState(f.ui, row, &appOwner, 7, sizeof(int)));
            *kit += 1;
            *app += 10;
            counters.push(kit);
        }
    };
    f.frame();
    f.frame();
    CHECK(*counters[0] == 2);
    CHECK(*counters[1] == 2);
    keys = Array<uint64_t>({2, 1});
    f.frame();
    CHECK(*counters[0] == 3);
    CHECK(*counters[1] == 3);
    ask = false;
    f.frame();
    ask = true;
    f.frame();
    CHECK(*counters[0] == 1);
}

TEST_CASE("retained state with a destroy function is destroyed when no round asks for it, and with the context") {
    static int destroyed;
    destroyed = 0;
    PrUiStateDestroyFn destroy = [](void* state) { destroyed += *static_cast<int*>(state); };
    static const char owner = 0;
    {
        UiFixture f;
        bool ask = true;
        PrLayoutNode box = kPrLayoutNodeNone;
        f.build = [&] {
            box = f.box(f.root, 0, 0, 10, 10);
            if (ask)
                *static_cast<int*>(prUiStateWithDestroy(f.ui, box, &owner, 0, sizeof(int), destroy)) = 1;
        };
        f.frame();
        CHECK(destroyed == 0);
        ask = false;
        f.frame();
        CHECK(destroyed == 1);
        ask = true;
        f.frame();
        CHECK(destroyed == 1);
    }
    CHECK(destroyed == 2);
}

TEST_CASE("a tween moves to its target over its duration and asks for frames while it moves") {
    UiFixture f;
    static const char owner = 0;
    float target = 0;
    float value = -1;
    f.build = [&] {
        PrLayoutNode node = f.box(f.root, 0, 0, 10, 10);
        value = prUiTween(f.ui, node, &owner, 1, target, 1000, 0, nullptr);
    };
    f.frame();
    CHECK(value == 0.0f);
    target = 10;
    f.frame(250);
    CHECK(value == doctest::Approx(0.0));
    CHECK(prUiOutput(f.ui).wantsFrame);
    f.frame(500);
    CHECK(value == doctest::Approx(5.0));
    f.frame(600);
    CHECK(value == 10.0f);
    CHECK_FALSE(prUiOutput(f.ui).wantsFrame);
}

TEST_CASE("a tween at its target asks for no frames within its duration, and one sent back before it moves holds") {
    UiFixture f;
    static const char owner = 0;
    float target = 0;
    float value = -1;
    f.build = [&] {
        PrLayoutNode node = f.box(f.root, 0, 0, 10, 10);
        value = prUiTween(f.ui, node, &owner, 1, target, 1000, 500, nullptr);
    };
    f.frame();
    f.frame(100);
    CHECK(value == 0.0f);
    CHECK_FALSE(prUiOutput(f.ui).wantsFrame);
    // Within its delay, the target changes and changes back, and nothing has moved.
    target = 10;
    f.frame(100);
    CHECK(prUiOutput(f.ui).wantsFrame);
    target = 0;
    f.frame(100);
    CHECK(value == 0.0f);
    CHECK_FALSE(prUiOutput(f.ui).wantsFrame);
}

TEST_CASE("a held press repeats after its delay, at its interval") {
    UiFixture f;
    uint32_t repeats = 0;
    f.build = [&] {
        PrLayoutNode node = f.box(f.root, 0, 0, 50, 50, PrUiFlag_Pressable);
        repeats += prUiPressRepeats(f.ui, node, 0, 500, 100);
    };
    f.frame();
    f.down(10, 10);
    f.frame();
    CHECK(repeats == 0);
    CHECK(prUiOutput(f.ui).wantsFrame);
    f.frame(450);
    CHECK(repeats == 0);
    f.frame(300);
    CHECK(repeats == 3);
}

TEST_CASE("a payload dragged from its source drops on the innermost target under the release") {
    UiFixture f;
    PrLayoutNode source = kPrLayoutNodeNone;
    PrLayoutNode target = kPrLayoutNodeNone;
    bool over = false;
    const PrUiPayload* dropped = nullptr;
    uint64_t droppedValue = 0;
    bool sourceClicked = false;
    bool draggedAtDrop = false;
    f.build = [&] {
        source = f.box(f.root, 0, 0, 50, 50, PrUiFlag_Pressable);
        if (prUiIsPressed(f.ui, source, 0))
            prUiDragStart(f.ui, source, 4, 1, 42, 0);
        sourceClicked = sourceClicked || prUiClicked(f.ui, source, 0);
        PrLayoutNode outer = f.box(f.root, 200, 200, 200, 200);
        prUiIsDropTarget(f.ui, outer, 1);
        target = f.box(outer, 10, 10, 50, 50);
        over = prUiIsDropTarget(f.ui, target, 1);
        dropped = prUiDropped(f.ui, target);
        if (dropped != nullptr) {
            droppedValue = dropped->value;
            // The round that drops the payload still reports it, so the target that takes it is still built.
            draggedAtDrop = prUiDragging(f.ui) != nullptr && prUiDragging(f.ui)->value == 42;
        }
    };
    f.frame();
    f.down(10, 10);
    f.frame();
    CHECK(prUiDragging(f.ui) == nullptr);
    f.move(220, 220);
    f.frame();
    REQUIRE(prUiDragging(f.ui) != nullptr);
    CHECK(prUiDragging(f.ui)->kind == 1);
    f.frame();
    CHECK(over);
    f.up(220, 220);
    f.frame();
    CHECK(droppedValue == 42);
    CHECK(draggedAtDrop);
    CHECK_FALSE(sourceClicked);
    CHECK(prUiDragging(f.ui) == nullptr);
}

TEST_CASE("Escape cancels a payload in flight") {
    UiFixture f;
    f.build = [&] {
        PrLayoutNode source = f.box(f.root, 0, 0, 50, 50, PrUiFlag_Pressable);
        if (prUiIsPressed(f.ui, source, 0))
            prUiDragStart(f.ui, source, 0, 1, 1, 0);
    };
    f.frame();
    f.down(10, 10);
    f.move(100, 100);
    f.frame();
    REQUIRE(prUiDragging(f.ui) != nullptr);
    f.key(PrAppKey_Escape);
    f.frame();
    CHECK(prUiDragging(f.ui) == nullptr);
}

TEST_CASE("a target takes only payloads of its kind, and a payload of another kind reaches the target around it") {
    UiFixture f;
    bool innerOver = false;
    bool outerOver = false;
    const PrUiPayload* dropped = nullptr;
    f.build = [&] {
        PrLayoutNode source = f.box(f.root, 0, 0, 50, 50, PrUiFlag_Pressable);
        if (prUiIsPressed(f.ui, source, 0))
            prUiDragStart(f.ui, source, 0, 2, 7, 0);
        PrLayoutNode outer = f.box(f.root, 200, 200, 200, 200);
        outerOver = prUiIsDropTarget(f.ui, outer, 2);
        PrLayoutNode inner = f.box(outer, 10, 10, 50, 50);
        innerOver = prUiIsDropTarget(f.ui, inner, 1);
        if (prUiDropped(f.ui, outer) != nullptr)
            dropped = prUiDropped(f.ui, outer);
    };
    f.frame();
    f.down(10, 10);
    f.move(220, 220);
    f.frame();
    f.frame();
    CHECK(outerOver);
    CHECK_FALSE(innerOver);
    f.up(220, 220);
    f.frame();
    CHECK(dropped != nullptr);
}

TEST_CASE("a system drag of files reaches a system target, which the output answers with a copy") {
    UiFixture f;
    bool over = false;
    PrAppDataFormFlags offered = 0;
    PrAppDataSource dropped = kPrAppDataSourceClipboard;
    f.build = [&] {
        PrLayoutNode target = f.box(f.root, 100, 100, 100, 100);
        const PrUiPayload* dragging = prUiDragging(f.ui);
        if (dragging != nullptr && dragging->kind == kPrUiPayloadKindSystem)
            offered = dragging->forms;
        over = prUiIsDropTarget(f.ui, target, kPrUiPayloadKindSystem);
        if (const PrUiPayload* payload = prUiDropped(f.ui, target))
            dropped = payload->drop;
    };
    f.frame();
    PrAppDragEvent drag{
        .position = {150, 150},
        .forms = PrAppDataFormFlag_Files,
        .operations = PrAppDragOperationFlag_Copy | PrAppDragOperationFlag_Move,
    };
    f.push(PrAppEvent{.kind = PrAppEventKind_DragEnter, .drag = drag});
    f.frame();
    f.frame();
    CHECK(over);
    CHECK(offered == PrAppDataFormFlag_Files);
    CHECK(prUiOutput(f.ui).dropOperation == PrAppDragOperation_Copy);

    // The drop names its content, which the target reads.
    drag.operation = PrAppDragOperation_Copy;
    drag.drop = 7;
    f.push(PrAppEvent{.kind = PrAppEventKind_Drop, .drag = drag});
    f.frame();
    CHECK(dropped == 7);
    CHECK(prUiDragging(f.ui) == nullptr);
    CHECK(prUiOutput(f.ui).dropOperation == PrAppDragOperation_None);
}

TEST_CASE("a drop's source outlives its event until the round that reports the drop, and a destroyed context's") {
    CountingWindow window;
    {
        UiFixture f;
        prUiSetWindow(f.ui, &window);
        int32_t heldWhileDropped = -1;
        f.build = [&] {
            PrLayoutNode target = f.box(f.root, 100, 100, 100, 100);
            prUiIsDropTarget(f.ui, target, kPrUiPayloadKindSystem);
            if (prUiDropped(f.ui, target) != nullptr)
                heldWhileDropped = window.counting.references;
        };
        f.frame();
        PrAppDragEvent drag{
            .position = {150, 150},
            .forms = PrAppDataFormFlag_Text,
            .operations = PrAppDragOperationFlag_Copy,
        };
        f.push(PrAppEvent{.kind = PrAppEventKind_DragEnter, .drag = drag});
        f.frame();
        drag.operation = PrAppDragOperation_Copy;
        drag.drop = 7;
        // The source is valid only during the event, so the context keeps it while the event waits.
        f.push(PrAppEvent{.kind = PrAppEventKind_Drop, .drag = drag});
        CHECK(window.counting.references == 1);
        f.frame();
        f.frame();
        CHECK(heldWhileDropped == 1);
        CHECK(window.counting.references == 0);
        // A drop that no round routed is released with the context.
        f.push(PrAppEvent{.kind = PrAppEventKind_Drop, .drag = drag});
        CHECK(window.counting.references == 1);
    }
    CHECK(window.counting.references == 0);
}

TEST_CASE("a drag that leaves the window ends the system's payload, and a refused operation falls back") {
    UiFixture f;
    f.build = [&] {
        PrLayoutNode target = f.box(f.root, 100, 100, 100, 100);
        prUiIsDropTarget(f.ui, target, 5);
    };
    f.frame();
    PrAppDragEvent drag{
        .position = {150, 150},
        .forms = PrAppDataFormFlag_Payload,
        .operations = PrAppDragOperationFlag_Copy,
        .payload = {.kind = 5, .value = 9},
    };
    f.push(PrAppEvent{.kind = PrAppEventKind_DragEnter, .drag = drag});
    f.frame();
    f.frame();
    REQUIRE(prUiDragging(f.ui) != nullptr);
    CHECK(prUiDragging(f.ui)->value == 9);
    CHECK(prUiDragging(f.ui)->source == kPrLayoutNodeNone);
    // A payload moves, but this source allows only a copy.
    CHECK(prUiOutput(f.ui).dropOperation == PrAppDragOperation_Copy);
    f.push(PrAppEvent{.kind = PrAppEventKind_DragLeave, .drag = drag});
    f.frame();
    CHECK(prUiDragging(f.ui) == nullptr);
}

TEST_CASE("a drag of content passes to the system once its press moves past the threshold, once for the press") {
    UiFixture f;
    DragWindow window;
    prUiSetWindow(f.ui, &window);
    PrLayoutNode source = kPrLayoutNodeNone;
    PrAppDragDesc desc{
        .content = {.forms = PrAppDataFormFlag_Text, .text = "dragged"},
        .operations = PrAppDragOperationFlag_Copy,
    };
    f.build = [&] {
        source = f.box(f.root, 0, 0, 50, 50, PrUiFlag_Pressable);
        prUiDragStartContent(f.ui, source, 4, &desc);
    };
    f.frame();
    f.down(10, 10);
    f.move(12, 10);
    f.frame();
    CHECK(window.starts == 0);
    f.move(30, 30);
    f.frame();
    f.move(40, 30);
    f.frame();
    REQUIRE(window.starts == 1);
    CHECK(window.started.content.forms == PrAppDataFormFlag_Text);
    CHECK(window.started.operations == PrAppDragOperationFlag_Copy);

    // The system takes the pointer, and the drag's end reports the content that left.
    f.push(PrAppEvent{.kind = PrAppEventKind_PointerCancel, .pointer = {.position = {40, 30}}});
    f.push(PrAppEvent{.kind = PrAppEventKind_DragEnd, .drag = {.operation = PrAppDragOperation_Copy}});
    PrAppDragOperation operation = PrAppDragOperation_None;
    uint32_t ends = 0;
    f.build = [&] {
        source = f.box(f.root, 0, 0, 50, 50, PrUiFlag_Pressable);
        prUiDragStartContent(f.ui, source, 4, &desc);
        PrAppDragOperation ended = PrAppDragOperation_None;
        const PrUiPayload* payload = prUiExportEnded(f.ui, &ended);
        if (payload != nullptr && payload->kind == kPrUiPayloadKindSystem) {
            ++ends;
            operation = ended;
        }
    };
    f.frame();
    CHECK(ends == 1);
    CHECK(operation == PrAppDragOperation_Copy);
    CHECK(window.starts == 1);
}

TEST_CASE("a payload that may leave the window passes to the system as the pointer leaves") {
    UiFixture f;
    DragWindow window;
    prUiSetWindow(f.ui, &window);
    PrLayoutNode source = kPrLayoutNodeNone;
    bool sourceOver = false;
    bool clicked = false;
    f.build = [&] {
        source = f.box(f.root, 0, 0, 50, 50, PrUiFlag_Pressable);
        if (prUiIsPressed(f.ui, source, 0))
            prUiDragStart(f.ui, source, 4, 3, 11, PrUiPayloadFlag_AnyWindow);
        clicked = clicked || prUiClicked(f.ui, source, 0);
        sourceOver = prUiIsDropTarget(f.ui, source, 3);
    };
    f.frame();
    f.down(10, 10);
    f.move(30, 30);
    f.frame();
    REQUIRE(prUiDragging(f.ui) != nullptr);
    CHECK(window.starts == 0);
    f.move(900, 30);
    f.frame();
    REQUIRE(window.starts == 1);
    CHECK(window.started.content.forms == PrAppDataFormFlag_Payload);
    CHECK(window.started.content.payload.kind == 3);
    CHECK(window.started.content.payload.value == 11);
    CHECK(window.started.operations == PrAppDragOperationFlag_Move);
    CHECK(prUiDragging(f.ui) == nullptr);

    // The system takes the pointer, and the press ends without a click.
    f.push(PrAppEvent{.kind = PrAppEventKind_PointerCancel, .pointer = {.position = {900, 30}}});
    f.frame();
    CHECK_FALSE(prUiIsPressed(f.ui, source, 0));
    // The payload returns over its own source, which is never its target.
    PrAppDragEvent drag{
        .position = {10, 10},
        .forms = PrAppDataFormFlag_Payload,
        .operations = PrAppDragOperationFlag_Move,
        .fromThisWindow = true,
        .payload = {.kind = 3, .value = 11},
    };
    f.push(PrAppEvent{.kind = PrAppEventKind_DragOver, .drag = drag});
    f.frame();
    f.frame();
    REQUIRE(prUiDragging(f.ui) != nullptr);
    CHECK(prUiDragging(f.ui)->source == source);
    CHECK_FALSE(sourceOver);
    CHECK(prUiOutput(f.ui).dropOperation == PrAppDragOperation_None);
    CHECK_FALSE(clicked);
    CHECK(window.starts == 1);
}

TEST_CASE("a payload that left the window reports how its drag ended, once, and a press forgets a lost end") {
    UiFixture f;
    DragWindow window;
    prUiSetWindow(f.ui, &window);
    PrLayoutNode source = kPrLayoutNodeNone;
    const PrUiPayload* ended = nullptr;
    PrAppDragOperation operation = PrAppDragOperation_Copy;
    f.build = [&] {
        source = f.box(f.root, 0, 0, 50, 50, PrUiFlag_Pressable);
        if (prUiIsPressed(f.ui, source, 0))
            prUiDragStart(f.ui, source, 4, 3, 11, PrUiPayloadFlag_AnyWindow);
        ended = prUiExportEnded(f.ui, &operation);
    };
    auto handOff = [&] {
        f.frame();
        f.down(10, 10);
        f.move(30, 30);
        f.frame();
        f.move(900, 30);
        f.frame();
        f.push(PrAppEvent{.kind = PrAppEventKind_PointerCancel, .pointer = {.position = {900, 30}}});
        f.frame();
    };
    handOff();
    REQUIRE(window.starts == 1);
    CHECK(ended == nullptr);
    // No window took the payload.
    f.push(PrAppEvent{.kind = PrAppEventKind_DragEnd, .drag = {.operation = PrAppDragOperation_None}});
    f.frame();
    REQUIRE(ended != nullptr);
    CHECK(ended->kind == 3);
    CHECK(ended->value == 11);
    CHECK(operation == PrAppDragOperation_None);
    f.frame();
    CHECK(ended == nullptr);

    // A DragEnd that never comes does not keep the next drag from starting.
    handOff();
    REQUIRE(window.starts == 2);
    f.down(10, 10);
    f.move(30, 30);
    f.frame();
    f.move(900, 30);
    f.frame();
    CHECK(window.starts == 3);
}

TEST_CASE("a pointer that leaves the window hovers nothing until it comes back") {
    UiFixture f;
    PrLayoutNode node = kPrLayoutNodeNone;
    bool hovered = false;
    f.build = [&] {
        node = f.box(f.root, 0, 0, 50, 50, PrUiFlag_Pressable);
        hovered = prUiIsHovered(f.ui, node);
    };
    f.frame();
    f.move(10, 10);
    f.frame();
    f.frame();
    CHECK(hovered);
    f.push(PrAppEvent{.kind = PrAppEventKind_PointerLeave, .pointer = {.position = PrVec2{10, 10}}});
    f.frame();
    f.frame();
    CHECK_FALSE(hovered);
    PrVec2 at{};
    CHECK_FALSE(prUiPointer(f.ui, nullptr, &at));
    f.push(PrAppEvent{.kind = PrAppEventKind_PointerEnter, .pointer = {.position = PrVec2{10, 10}}});
    f.frame();
    f.frame();
    CHECK(hovered);
}

TEST_CASE("a node that the pointer leaves receives a leave, unless it captured the pointer") {
    UiFixture f;
    PrLayoutNode outer = kPrLayoutNodeNone;
    PrLayoutNode inner = kPrLayoutNodeNone;
    uint32_t outerLeaves = 0;
    uint32_t innerLeaves = 0;
    auto leaves = [&](PrLayoutNode node) {
        uint32_t count = 0;
        PrUiEvents events = prUiEvents(f.ui, node);
        for (uint32_t i = 0; i < events.count; ++i)
            count += events.events[i].kind == PrAppEventKind_PointerLeave ? 1 : 0;
        return count;
    };
    f.build = [&] {
        outer = f.box(f.root, 0, 0, 100, 100, PrUiFlag_Pressable);
        inner = f.box(outer, 0, 0, 50, 50, PrUiFlag_Pressable);
        outerLeaves += leaves(outer);
        innerLeaves += leaves(inner);
    };
    f.frame();
    f.move(10, 10);
    f.frame();
    // Moving from a node to its ancestor leaves the node and not the ancestor, which still holds the pointer.
    f.move(80, 80);
    f.frame();
    CHECK(innerLeaves == 1);
    CHECK(outerLeaves == 0);
    // Leaving the window leaves the node under the pointer.
    f.push(PrAppEvent{.kind = PrAppEventKind_PointerLeave, .pointer = {.position = PrVec2{80, 80}}});
    f.frame();
    CHECK(outerLeaves == 1);
    // A press captures the pointer, which moves out without leaving the node, until the release lets go of it.
    f.move(10, 10);
    f.frame();
    f.down(10, 10);
    f.move(200, 200);
    f.frame();
    CHECK(innerLeaves == 1);
    f.up(200, 200);
    f.frame();
    CHECK(innerLeaves == 2);
}

TEST_CASE("a pointer cancel ends a press without a click") {
    UiFixture f;
    PrLayoutNode node = kPrLayoutNodeNone;
    bool clicked = false;
    f.build = [&] {
        node = f.box(f.root, 0, 0, 50, 50, PrUiFlag_Pressable);
        clicked = clicked || prUiClicked(f.ui, node, 0);
    };
    f.frame();
    f.down(10, 10);
    f.frame();
    CHECK(prUiIsPressed(f.ui, node, 0));
    f.push(PrAppEvent{.kind = PrAppEventKind_PointerCancel, .pointer = {.position = PrVec2{10, 10}}});
    f.up(10, 10);
    f.frame();
    CHECK_FALSE(prUiIsPressed(f.ui, node, 0));
    CHECK_FALSE(clicked);
}

TEST_CASE("reveal scrolls a node into its scroll container's view") {
    UiFixture f;
    PrLayoutNode scroller = kPrLayoutNodeNone;
    PrLayoutNode item = kPrLayoutNodeNone;
    bool reveal = false;
    f.build = [&] {
        PrLayoutNode content = kPrLayoutNodeNone;
        scroller = f.scroller(f.root, 0, 0, 200, 200, 200, 1000, &content);
        item = f.box(content, 0, 500, 50, 50);
        if (reveal) {
            prUiReveal(f.ui, item, PrUiScrollBehavior_Instant);
            reveal = false;
        }
    };
    f.frame();
    reveal = true;
    f.frame();
    CHECK(prLayoutNodeScroll(f.tree, scroller).y == prLayoutUnitFromPx(350).raw);
}

TEST_CASE("focus that Tab or a group's arrows move scrolls into view, by the least that shows it") {
    UiFixture f;
    PrLayoutNode scroller = kPrLayoutNodeNone;
    PrLayoutNode items[3] = {};
    PrLayoutNode last = kPrLayoutNodeNone;
    f.build = [&] {
        PrLayoutNode content = kPrLayoutNodeNone;
        scroller = f.scroller(f.root, 0, 0, 200, 200, 200, 1000, &content);
        PrLayoutNode group = f.box(content, 0, 0, 200, 1000);
        prUiAddFlags(f.ui, group, PrUiFlag_FocusGroupY);
        for (uint32_t i = 0; i < 3; ++i)
            items[i] = f.box(group, 0, float(i) * 300, 50, 50, PrUiFlag_Focusable);
        last = f.box(content, 0, 950, 50, 50, PrUiFlag_Focusable);
    };
    f.frame();
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == items[0]);
    CHECK(prLayoutNodeScroll(f.tree, scroller).y == 0);
    f.key(PrAppKey_Down);
    f.frame();
    CHECK(prUiFocus(f.ui) == items[1]);
    CHECK(prLayoutNodeScroll(f.tree, scroller).y == prLayoutUnitFromPx(150).raw);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == last);
    CHECK(prLayoutNodeScroll(f.tree, scroller).y == prLayoutUnitFromPx(800).raw);
}

TEST_CASE("a frame that declares the same tree lays nothing out, with input or without") {
    UiFixture f;
    f.build = [&] {
        for (uint32_t i = 0; i < 20; ++i)
            f.box(f.root, 0, 20 * float(i), 100, 18, PrUiFlag_Pressable);
    };
    f.frame();
    f.frame();
    CHECK(prLayoutTreeStats(f.tree).blocksLaidOut == 0);
    f.move(10, 10);
    f.frame();
    CHECK(prLayoutTreeStats(f.tree).blocksLaidOut == 0);
    CHECK(prLayoutTreeStats(f.tree).frameNodesMade == 0);
}

TEST_CASE("the node that holds a press keeps its cursor while the pointer leaves it") {
    UiFixture f;
    f.build = [&] {
        PrLayoutNode handle = f.box(f.root, 0, 0, 50, 50, PrUiFlag_Pressable);
        prUiSetCursor(f.ui, handle, PrAppCursor_ResizeX);
        PrLayoutNode other = f.box(f.root, 100, 0, 50, 50, PrUiFlag_Pressable);
        prUiSetCursor(f.ui, other, PrAppCursor_Hand);
    };
    f.frame();
    f.down(10, 10);
    f.frame();
    CHECK(prUiOutput(f.ui).cursor == PrAppCursor_ResizeX);
    f.push(PrAppEvent{.kind = PrAppEventKind_PointerMove, .pointer = {.position = PrVec2{120, 10}}});
    f.frame();
    CHECK(prUiOutput(f.ui).cursor == PrAppCursor_ResizeX);
    f.up(120, 10);
    f.frame();
    CHECK(prUiOutput(f.ui).cursor == PrAppCursor_Hand);
}

TEST_CASE("a key is local to its parent, whose identity is its own key or its node, and holds from round to round") {
    UiFixture f;
    uint64_t keys[5] = {};
    f.build = [&] {
        PrLayoutNode panel = f.box(f.root, 0, 0, 10, 10, 0, 1);
        PrLayoutNode other = f.box(f.root, 0, 0, 10, 10, 0, 2);
        PrLayoutNode inside = f.box(panel, 0, 0, 10, 10);
        keys[0] = prUiLayoutKey(f.ui, panel, 7);
        keys[1] = prUiLayoutKey(f.ui, inside, 7);
        keys[2] = prUiLayoutKey(f.ui, other, 7);
        keys[3] = prUiLayoutKey(f.ui, panel, 8);
        keys[4] = prUiLayoutKey(f.ui, panel, 0);
    };
    f.frame();
    // The same key under different parents names different nodes, keyed or not.
    CHECK(keys[0] != 0);
    CHECK(keys[1] != keys[0]);
    CHECK(keys[2] != keys[0]);
    CHECK(keys[3] != keys[0]);
    CHECK(keys[4] == 0);
    uint64_t before[5];
    for (uint32_t i = 0; i < 5; ++i)
        before[i] = keys[i];
    f.frame();
    for (uint32_t i = 0; i < 5; ++i)
        CHECK(keys[i] == before[i]);
}

TEST_CASE("a keyed container keeps its nodes and their state when an unkeyed sibling before it comes or goes") {
    UiFixture f;
    static const char owner = 0;
    bool extra = false;
    PrLayoutNode field = kPrLayoutNodeNone;
    int* state = nullptr;
    f.build = [&] {
        PrLayoutNode form = f.box(f.root, 0, 0, 400, 400);
        if (extra)
            f.box(form, 0, 0, 10, 10);
        // The panel's key keeps what is inside it, unkeyed, as the unkeyed box before it comes and goes.
        PrLayoutNode panel = f.box(form, 0, 0, 100, 100, 0, 1);
        field = f.box(panel, 0, 0, 10, 10);
        state = static_cast<int*>(prUiState(f.ui, field, &owner, 0, sizeof(int)));
    };
    f.frame();
    *state = 42;
    PrLayoutNode before = field;
    extra = true;
    f.frame();
    CHECK(field == before);
    CHECK(*state == 42);
    extra = false;
    f.frame();
    CHECK(field == before);
    CHECK(*state == 42);
}

TEST_CASE("one key under two parents names two nodes, and one key twice under one parent is a duplicate") {
    UiFixture f;
    f.allowsDuplicates = true;
    bool twice = false;
    f.build = [&] {
        PrLayoutNode left = f.box(f.root, 0, 0, 100, 100);
        PrLayoutNode right = f.box(f.root, 0, 0, 100, 100);
        f.box(left, 0, 0, 10, 10, 0, 2);
        f.box(right, 0, 0, 10, 10, 0, 2);
        if (twice)
            f.box(right, 0, 0, 10, 10, 0, 2);
    };
    f.frame();
    CHECK(prLayoutTreeDuplicateKeys(f.tree, nullptr, 0) == 0);
    twice = true;
    for (uint32_t i = 0; i < 2; ++i) {
        f.frame();
        CHECK(prLayoutTreeDuplicateKeys(f.tree, nullptr, 0) == 1);
    }
}

TEST_CASE("the overlay covers the root above its content, lets the pointer through, and exists only while asked for") {
    UiFixture f;
    bool floating = true;
    PrLayoutNode content = kPrLayoutNodeNone;
    PrLayoutNode menu = kPrLayoutNodeNone;
    PrLayoutNode overlay = kPrLayoutNodeNone;
    bool contentClicked = false;
    f.build = [&] {
        // The overlay is asked for before the content is created, and still stacks above it.
        overlay = floating ? prUiOverlay(f.ui) : kPrLayoutNodeNone;
        content = f.box(f.root, 0, 0, 800, 600, PrUiFlag_Pressable, 0, 5, true);
        contentClicked = contentClicked || prUiClicked(f.ui, content, 0);
        if (floating) {
            CHECK(prUiOverlay(f.ui) == overlay);
            menu = f.box(overlay, 100, 100, 50, 50, PrUiFlag_Pressable);
        }
    };
    f.frame();
    PrRect bounds = prLayoutRectToPx(prLayoutNodeBounds(f.tree, overlay, PrLayoutCoordinates_Viewport));
    CHECK(bounds.right == 800.0f);
    CHECK(bounds.bottom == 600.0f);
    PrLayoutNode first = overlay;
    f.frame();
    CHECK(overlay == first);
    // A press on the menu reaches the menu, and a press elsewhere passes through the overlay to the content.
    f.down(110, 110);
    f.frame();
    CHECK(prUiIsPressed(f.ui, menu, 0));
    f.up(110, 110);
    f.press(400, 400);
    f.frame();
    CHECK(contentClicked);
    floating = false;
    f.frame();
    CHECK_FALSE(prLayoutNodeIsValid(f.tree, first));
}

TEST_CASE("a portal that takes focus moves it in as it opens, to its default node or its first, and gives it back") {
    UiFixture f;
    bool open = false;
    bool withDefault = false;
    PrLayoutNode trigger = kPrLayoutNodeNone;
    PrLayoutNode items[3] = {};
    uint32_t sawFocus = 0;          // the rounds whose build saw focus in the portal
    f.build = [&] {
        trigger = f.box(f.root, 0, 0, 50, 20, PrUiFlag_Focusable | PrUiFlag_Pressable, 1);
        if (prUiActivated(f.ui, trigger))
            open = !open;
        if (!open)
            return;
        PrUiPortalDesc popup{
            .kind = PrUiPortalKind_Popup,
            .placement = {.anchor = PrRect{0, 0, 50, 20}},
            .takesFocus = true,
        };
        PrLayoutNode portal = prUiPortal(f.ui, prHashString("menu", 0), &popup, 0);
        // A node that takes no focus comes first, and is passed over.
        f.block(portal, 50, 20, 0);
        for (uint32_t i = 0; i < 3; ++i) {
            PrUiFlags flags = PrUiFlag_Focusable | (withDefault && i == 2 ? PrUiFlag_FocusDefault : 0);
            items[i] = f.block(portal, 50, 20, flags);
        }
        if (prUiIsFocusWithin(f.ui, portal))
            ++sawFocus;
    };
    f.frame();
    f.press(25, 10);
    f.frame();
    REQUIRE(open);
    CHECK(prUiFocus(f.ui) == items[0]);
    CHECK(sawFocus != 0);
    // Closing gives focus back to the trigger, and the default item takes it at the next opening.
    f.key(PrAppKey_Escape);
    open = false;
    f.frame();
    CHECK(prUiFocus(f.ui) == trigger);
    withDefault = true;
    f.key(PrAppKey_Enter);
    f.frame();
    REQUIRE(open);
    CHECK(prUiFocus(f.ui) == items[2]);
}

TEST_CASE("Tab traversal stays within the topmost modal dialog") {
    UiFixture f;
    PrLayoutNode behind = kPrLayoutNodeNone;
    PrLayoutNode fields[2] = {};
    f.build = [&] {
        behind = f.box(f.root, 0, 0, 50, 20, PrUiFlag_Focusable, 1);
        PrUiPortalDesc dialog{.kind = PrUiPortalKind_Dialog, .modal = true, .takesFocus = true};
        PrLayoutNode portal = prUiPortal(f.ui, prHashString("dialog", 0), &dialog, 0);
        for (uint32_t i = 0; i < 2; ++i)
            fields[i] = f.block(portal, 50, 20, PrUiFlag_Focusable);
    };
    f.frame();
    CHECK(prUiFocus(f.ui) == fields[0]);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == fields[1]);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == fields[0]);
    f.key(PrAppKey_Tab, PrAppModifierFlag_Shift);
    f.frame();
    CHECK(prUiFocus(f.ui) == fields[1]);
    CHECK(prUiFocus(f.ui) != behind);
}

TEST_CASE("a portal that closes with focus inside it gives focus back to the node that had it when it opened") {
    UiFixture f;
    uint32_t open = 0;              // the number of nested portals that show
    PrLayoutNode focusTo = kPrLayoutNodeNone;
    PrLayoutNode trigger = kPrLayoutNodeNone;
    PrLayoutNode other = kPrLayoutNodeNone;
    PrLayoutNode items[2] = {};
    f.build = [&] {
        trigger = f.box(f.root, 0, 0, 50, 20, PrUiFlag_Focusable, 1);
        other = f.box(f.root, 0, 30, 50, 20, PrUiFlag_Focusable, 2);
        PrLayoutNode from = trigger;
        for (uint32_t i = 0; i < open; ++i) {
            PrUiPortalDesc popup{.kind = PrUiPortalKind_Popup, .placement = {.anchor = PrRect{0, 0, 50, 20}}};
            PrLayoutNode portal = prUiPortal(f.ui, prHashString("menu", i), &popup, 0);
            items[i] = f.block(portal, 50, 20, PrUiFlag_Focusable);
            from = items[i];
        }
        if (focusTo != kPrLayoutNodeNone) {
            prUiSetFocus(f.ui, focusTo == trigger ? trigger : from);
            focusTo = kPrLayoutNodeNone;
        }
    };
    f.frame();
    focusTo = trigger;
    f.frame();
    REQUIRE(prUiFocus(f.ui) == trigger);

    // A menu takes focus from the trigger, and gives it back as it closes.
    open = 1;
    f.frame();
    focusTo = items[0];
    f.frame();
    CHECK(prUiFocus(f.ui) == items[0]);
    open = 0;
    f.frame();
    CHECK(prUiFocus(f.ui) == trigger);

    // A submenu opened from the menu's item closes with the menu, and focus passes back through both.
    open = 1;
    f.frame();
    focusTo = items[0];
    f.frame();
    open = 2;
    f.frame();
    focusTo = items[1];
    f.frame();
    CHECK(prUiFocus(f.ui) == items[1]);
    open = 0;
    f.frame();
    CHECK(prUiFocus(f.ui) == trigger);

    // A round that asks for focus elsewhere as the menu closes keeps that focus.
    open = 1;
    f.frame();
    focusTo = items[0];
    f.frame();
    open = 0;
    f.build = [&, build = f.build] {
        build();
        prUiSetFocus(f.ui, other);
    };
    f.frame();
    CHECK(prUiFocus(f.ui) == other);
}

TEST_CASE("content that comes to show moves in from hidden, and content that comes to hide stays, inert, while it moves out") {
    UiFixture f;
    static const char owner = 0;
    bool shown = false;
    PrUiPresence presence{};
    PrLayoutNode trigger = kPrLayoutNodeNone;
    PrLayoutNode item = kPrLayoutNodeNone;
    bool focusItem = false;
    bool itemDisabled = false;
    f.build = [&] {
        trigger = f.box(f.root, 0, 0, 50, 20, PrUiFlag_Focusable, 1);
        presence = prUiPresence(f.ui, trigger, &owner, 0, shown, 200, 100, nullptr);
        item = kPrLayoutNodeNone;
        if (!presence.present)
            return;
        PrUiPortalDesc popup{.kind = PrUiPortalKind_Popup, .placement = {.anchor = PrRect{0, 0, 50, 20}}};
        PrUiFlags flags = presence.leaving ? PrUiFlags(PrUiFlag_Inert) : PrUiFlags(0);
        PrLayoutNode portal = prUiPortal(f.ui, prHashString("menu", 0), &popup, flags);
        item = f.block(portal, 50, 20, PrUiFlag_Focusable);
        itemDisabled = prUiIsDisabled(f.ui, item);
        if (focusItem) {
            prUiSetFocus(f.ui, item);
            focusItem = false;
        }
    };
    f.frame(50);
    CHECK_FALSE(presence.present);
    prUiSetFocus(f.ui, trigger);
    f.frame(50);
    REQUIRE(prUiFocus(f.ui) == trigger);

    // The first show moves in from hidden.
    shown = true;
    f.frame(50);
    CHECK(presence.present);
    CHECK_FALSE(presence.leaving);
    CHECK(presence.progress == 0);
    focusItem = true;
    f.frame(100);
    CHECK(presence.progress == doctest::Approx(0.5));
    CHECK(prUiFocus(f.ui) == item);
    f.frame(100);
    CHECK(presence.progress == 1);

    // Hiding leaves the content present and inert as it moves out, and focus goes back to the trigger at once.
    shown = false;
    f.frame(50);
    CHECK(presence.present);
    CHECK(presence.leaving);
    CHECK(prUiFocus(f.ui) == trigger);
    f.frame(50);
    CHECK(presence.progress == doctest::Approx(0.5));
    CHECK(itemDisabled);
    f.frame(100);
    CHECK_FALSE(presence.present);
    CHECK(item == kPrLayoutNodeNone);
}

TEST_CASE("without a host, a popup floats in the overlay against its anchor, and a modal dialog covers its parent") {
    UiFixture f;
    bool dialog = false;
    PrLayoutNode under = kPrLayoutNodeNone;
    PrLayoutNode popup = kPrLayoutNodeNone;
    PrLayoutNode shown = kPrLayoutNodeNone;
    bool underPressed = false;
    f.build = [&] {
        under = f.box(f.root, 0, 0, 800, 600, PrUiFlag_Pressable);
        underPressed = underPressed || prUiIsPressed(f.ui, under, 0);
        PrUiPortalDesc desc{
            .kind = PrUiPortalKind_Popup,
            .placement = {.anchor = PrRect{10, 560, 110, 590}, .adjust = PrAppPopupAdjustFlag_Flip},
        };
        if (dialog)
            desc = PrUiPortalDesc{.kind = PrUiPortalKind_Dialog, .modal = true};
        popup = prUiPortal(f.ui, prHashString("popup", 0), &desc, 0);
        shown = f.block(popup, 200, 100);
    };
    // The first layout gives the popup its extent, by which the next round places it above its anchor.
    f.frame();
    f.frame();
    PrRect r = prLayoutRectToPx(prLayoutNodeBounds(f.tree, shown, PrLayoutCoordinates_Viewport));
    CHECK(r.left == 10.0f);
    CHECK(r.top == 460.0f);
    CHECK(r.bottom == 560.0f);
    CHECK(prUiNodeViewport(f.ui, shown) == kPrUiViewportMain);
    // A press beside the popup reaches what is under it.
    f.down(400, 100);
    f.frame();
    CHECK(underPressed);
    f.up(400, 100);
    f.frame();
    // A modal dialog is centered, and its cover takes the press.
    dialog = true;
    underPressed = false;
    f.frame();
    f.frame();
    r = prLayoutRectToPx(prLayoutNodeBounds(f.tree, shown, PrLayoutCoordinates_Viewport));
    CHECK(r.left == 300.0f);
    CHECK(r.top == 250.0f);
    f.down(20, 20);
    f.frame();
    CHECK_FALSE(underPressed);
}

TEST_CASE("a press inside a portal is a press within its owner, and hover stays within the portal") {
    UiFixture f;
    PrLayoutNode owner = kPrLayoutNodeNone;
    PrLayoutNode shown = kPrLayoutNodeNone;
    bool outsideOwner = false;
    bool ownerHovered = false;
    f.build = [&] {
        PrLayoutNode panel = f.box(f.root, 0, 0, 800, 600, PrUiFlag_Pressable);
        owner = f.box(panel, 10, 10, 100, 30, PrUiFlag_Pressable);
        outsideOwner = outsideOwner || prUiPressedOutside(f.ui, owner, 0);
        ownerHovered = prUiIsHovered(f.ui, owner);
        PrUiPortalDesc desc{
            .kind = PrUiPortalKind_Popup,
            .placement = {.anchor = PrRect{10, 40, 110, 70}},
            .owner = owner,
        };
        PrLayoutNode portal = prUiPortal(f.ui, prHashString("popup", 0), &desc, 0);
        shown = f.block(portal, 200, 100);
    };
    f.frame();
    f.frame();
    PrRect r = prLayoutRectToPx(prLayoutNodeBounds(f.tree, shown, PrLayoutCoordinates_Viewport));
    // The pointer over the portal hovers what it shows, and not its owner.
    f.move(r.left + 5, r.top + 5);
    f.frame();
    CHECK_FALSE(ownerHovered);
    // A press there is not outside the owner.
    f.down(r.left + 5, r.top + 5);
    f.frame();
    CHECK_FALSE(outsideOwner);
    f.up(r.left + 5, r.top + 5);
    f.frame();
    // A press beside both is.
    f.down(400, 500);
    f.frame();
    CHECK(outsideOwner);
}

TEST_CASE("without a host, a dialog against an edge of its parent is as long as the edge") {
    UiFixture f;
    PrUiDialogEdge edge = PrUiDialogEdge_End;
    PrLayoutNode sheet = kPrLayoutNodeNone;
    f.build = [&] {
        PrUiPortalDesc desc{.kind = PrUiPortalKind_Dialog, .dialog = {.edge = edge}, .modal = true};
        sheet = prUiPortal(f.ui, prHashString("sheet", 0), &desc, 0);
        bool across = edge == PrUiDialogEdge_Start || edge == PrUiDialogEdge_End;
        f.block(sheet, across ? 240 : 800, across ? 100 : 120);
    };
    f.frame();
    PrRect r = prLayoutRectToPx(prLayoutNodeBounds(f.tree, sheet, PrLayoutCoordinates_Viewport));
    CHECK(r.left == 560.0f);
    CHECK(r.right == 800.0f);
    CHECK(r.top == 0.0f);
    CHECK(r.bottom == 600.0f);
    edge = PrUiDialogEdge_Start;
    f.frame();
    r = prLayoutRectToPx(prLayoutNodeBounds(f.tree, sheet, PrLayoutCoordinates_Viewport));
    CHECK(r.left == 0.0f);
    CHECK(r.bottom == 600.0f);
    edge = PrUiDialogEdge_Bottom;
    f.frame();
    r = prLayoutRectToPx(prLayoutNodeBounds(f.tree, sheet, PrLayoutCoordinates_Viewport));
    CHECK(r.top == 480.0f);
    CHECK(r.bottom == 600.0f);
    CHECK(r.right - r.left == 800.0f);
}

struct TestDesktop;

// A window of a test desktop, whose content is at `origin` on the desktop's one display, which converts its points to
// and from that display. It keeps what it was created with and what was asked of it.
struct DesktopWindow : PrAppWindow {
    TestDesktop* desktop;
    uint32_t serial;                // the window's place among those that the desktop opened
    PrVec2 origin;
    PrAppWindowDesc desc;
    PrUVec2 extent;
    PrAppPopupPlacement placement;
    uint32_t frameRequests;

    // Makes the window, whose storage is zeroed, a window of `on` at `at`.
    void place(TestDesktop* on, PrVec2 at);
};

// A Desktop application that opens each window at `nextOrigin`, which moves right past it. The windows that it opened
// and that are still open are in `opened`, in the order that they opened.
struct TestDesktop : PrApp {
    DesktopWindow main{};
    PrVec2 nextOrigin{400, 300};
    Array<DesktopWindow*> opened;
    uint32_t windows = 0;           // the windows that the desktop has opened

    TestDesktop() : PrApp{} {
        main.place(this, PrVec2{100, 100});
        windowModelFn = [](const PrApp*) -> PrAppWindowModel { return PrAppWindowModel_Desktop; };
        windowCreateFn = [](PrApp* app, const PrAppWindowDesc* desc, PrAppWindow* PR_NULLABLE* out) -> PrStatus {
            TestDesktop* d = static_cast<TestDesktop*>(app);
            DesktopWindow* window = allocZeroed<DesktopWindow>();
            window->place(d, d->nextOrigin);
            window->serial = d->windows++;
            window->desc = *desc;
            window->extent = desc->extent;
            window->placement = desc->popup;
            d->opened.push(window);
            d->nextOrigin.x += 1000;
            *out = window;
            return PrStatus_Ok;
        };
    }

    ~TestDesktop() {
        REQUIRE(opened.isEmpty());
    }
};

void DesktopWindow::place(TestDesktop* on, PrVec2 at) {
    desktop = on;
    origin = at;
    destroyFn = [](PrAppWindow* window) {
        DesktopWindow* w = static_cast<DesktopWindow*>(window);
        Array<DesktopWindow*>& opened = w->desktop->opened;
        opened.erase(opened.find(w));
        prMemoryFree(w);
    };
    appFn = [](const PrAppWindow* window) -> PrApp* { return static_cast<const DesktopWindow*>(window)->desktop; };
    requestFrameFn = [](PrAppWindow* window) { ++static_cast<DesktopWindow*>(window)->frameRequests; };
    setExtentFn = [](PrAppWindow* window, PrUVec2 extent) { static_cast<DesktopWindow*>(window)->extent = extent; };
    setPopupPlacementFn = [](PrAppWindow* window, const PrAppPopupPlacement* placement) {
        static_cast<DesktopWindow*>(window)->placement = *placement;
    };
    pointToDisplayFn = [](const PrAppWindow* window, PrVec2 point, PrAppDisplayPosition* out) {
        PrVec2 o = static_cast<const DesktopWindow*>(window)->origin;
        *out = PrAppDisplayPosition{.display = 1, .position = PrVec2{o.x + point.x, o.y + point.y}};
        return true;
    };
    pointFromDisplayFn = [](const PrAppWindow* window, const PrAppDisplayPosition* position, PrVec2* out) {
        PrVec2 o = static_cast<const DesktopWindow*>(window)->origin;
        *out = PrVec2{position->position.x - o.x, position->position.y - o.y};
        return true;
    };
}

TEST_CASE("a Desktop context opens a window for each portal against its parent's, and moves, routes and closes it") {
    TestDesktop desktop;
    UiFixture f;
    prUiSetWindow(f.ui, &desktop.main);
    bool open = true;
    bool dialog = false;
    PrUiViewport subParent = kPrUiViewportMain;
    float width = 100;
    PrRect anchor{10, 10, 60, 60};
    PrLayoutNode item = kPrLayoutNodeNone;
    PrLayoutNode inner = kPrLayoutNodeNone;
    bool itemClicked = false;
    f.build = [&] {
        if (!open)
            return;
        PrUiPortalDesc popup{.kind = PrUiPortalKind_Popup, .placement = {.anchor = anchor}};
        if (dialog)
            popup = PrUiPortalDesc{.kind = PrUiPortalKind_Dialog, .modal = true};
        PrLayoutNode portal = prUiPortal(f.ui, prHashString("menu", 0), &popup, 0);
        item = f.block(portal, width, 40, PrUiFlag_Pressable);
        itemClicked = itemClicked || prUiClicked(f.ui, item, 0);
        // A second portal floats from the main viewport, or from the first portal's.
        PrUiPortalDesc sub{.kind = PrUiPortalKind_Popup, .parent = subParent};
        PrLayoutNode later = prUiPortal(f.ui, prHashString("submenu", 0), &sub, 0);
        inner = f.block(later, 50, 20);
    };
    f.frame();
    f.frame();
    REQUIRE(desktop.opened.count() == 2);
    DesktopWindow* menu = desktop.opened[0];
    DesktopWindow* submenu = desktop.opened[1];
    PrUiViewport viewport = prUiNodeViewport(f.ui, item);
    CHECK(viewport != kPrUiViewportMain);
    CHECK(menu->desc.role == PrAppWindowRole_Popup);
    CHECK(menu->desc.parent == &desktop.main);
    CHECK(submenu->desc.parent == &desktop.main);
    CHECK(menu->extent.x == 100);
    CHECK(menu->extent.y == 40);
    CHECK(menu->frameRequests != 0);
    // The portal's window is captured through its presenter, and answers with no pixels before it has one.
    bool answered = false;
    CHECK(prAppWindowRequestCapture(menu, [](void* PR_NULLABLE context, PrPixelView rgba) {
        *static_cast<bool*>(context) = rgba.data == nullptr;
    }, &answered));
    CHECK(answered);

    // The portal's window shows the context's cursor. Without a renderer it presents nothing, so it draws again at the
    // context's next frame, though nothing changed.
    PrAppFrame frame{.extent = PrVec2{100, 40}, .display = {.pixelRatio = 1}};
    auto present = [&](DesktopWindow* window) {
        return window->desc.handler.frame(window->desc.handler.context, window, &frame);
    };
    PrAppOutput output = present(menu);
    CHECK(output.cursor == prUiOutput(f.ui).cursor);
    uint32_t requests = menu->frameRequests;
    f.frame();
    CHECK(menu->frameRequests == requests + 1);

    // The window's events go to the portal's viewport, and ask the context's window for the frame that routes them. A
    // request to close the window is not taken.
    uint32_t mainRequests = desktop.main.frameRequests;
    PrAppEvent down{
        .kind = PrAppEventKind_PointerDown,
        .pointer = {.position = PrVec2{20, 10}, .button = 0, .clicks = 1},
    };
    PrAppEvent up{.kind = PrAppEventKind_PointerUp, .pointer = {.position = PrVec2{20, 10}, .button = 0}};
    PrAppEvent closing{.kind = PrAppEventKind_CloseRequested};
    menu->desc.handler.event(menu->desc.handler.context, menu, &down);
    menu->desc.handler.event(menu->desc.handler.context, menu, &up);
    menu->desc.handler.event(menu->desc.handler.context, menu, &closing);
    CHECK(desktop.main.frameRequests == mainRequests + 2);
    f.frame();
    f.frame();
    CHECK(itemClicked);
    CHECK(desktop.opened.count() == 2);

    // A portal that floats from another viewport opens again, against that viewport's window.
    uint32_t submenuSerial = submenu->serial;
    subParent = viewport;
    f.frame();
    REQUIRE(desktop.opened.count() == 2);
    CHECK(desktop.opened[0] == menu);
    CHECK(desktop.opened[1]->serial != submenuSerial);
    CHECK(desktop.opened[1]->desc.parent == menu);

    // A wider portal resizes its window, and a new anchor moves it.
    width = 120;
    anchor = PrRect{20, 10, 70, 60};
    f.frame();
    f.frame();
    CHECK(menu->extent.x == 120);
    CHECK(menu->placement.anchor.left == 20);

    // A portal that becomes a dialog opens another window, after the first and the one that floats from it close.
    uint32_t menuSerial = menu->serial;
    dialog = true;
    f.frame();
    f.frame();
    REQUIRE(desktop.opened.count() == 2);
    CHECK(desktop.opened[0]->serial != menuSerial);
    CHECK(desktop.opened[0]->desc.role == PrAppWindowRole_Dialog);
    CHECK(desktop.opened[0]->desc.modal);

    // Portals that close close their windows, and so does a context that leaves its window.
    open = false;
    f.frame();
    CHECK(desktop.opened.isEmpty());
    open = true;
    f.frame();
    f.frame();
    CHECK(desktop.opened.count() == 2);
    prUiSetWindow(f.ui, nullptr);
    CHECK(desktop.opened.isEmpty());
    f.frame();
    CHECK(desktop.opened.isEmpty());
    CHECK(prUiNodeViewport(f.ui, item) == kPrUiViewportMain);
}

TEST_CASE("a context whose window has no windows for its portals shows them in the overlay") {
    TestDesktop desktop;
    desktop.windowModelFn = [](const PrApp*) -> PrAppWindowModel { return PrAppWindowModel_Single; };
    UiFixture f;
    prUiSetWindow(f.ui, &desktop.main);
    PrLayoutNode item = kPrLayoutNodeNone;
    f.build = [&] {
        PrUiPortalDesc popup{.kind = PrUiPortalKind_Popup, .placement = {.anchor = PrRect{10, 10, 60, 60}}};
        item = f.block(prUiPortal(f.ui, prHashString("menu", 0), &popup, 0), 100, 40);
    };
    f.frame();
    f.frame();
    CHECK(desktop.opened.isEmpty());
    CHECK(prUiNodeViewport(f.ui, item) == kPrUiViewportMain);
    prUiSetWindow(f.ui, nullptr);
}

TEST_CASE("a Desktop context shows each portal in a viewport of its own, which the pointer reaches from a capture elsewhere") {
    TestDesktop desktop;
    UiFixture f;
    prUiSetWindow(f.ui, &desktop.main);
    PrLayoutNode handle = kPrLayoutNodeNone;
    PrLayoutNode item = kPrLayoutNodeNone;
    bool itemHovered = false;
    bool itemClicked = false;
    f.build = [&] {
        handle = f.box(f.root, 10, 10, 50, 50, PrUiFlag_Pressable);
        PrUiPortalDesc popup{.kind = PrUiPortalKind_Popup, .placement = {.anchor = PrRect{10, 10, 60, 60}}};
        PrLayoutNode portal = prUiPortal(f.ui, prHashString("menu", 0), &popup, 0);
        item = f.block(portal, 100, 40, PrUiFlag_Pressable | PrUiFlag_Focusable);
        itemHovered = prUiIsHovered(f.ui, item);
        itemClicked = itemClicked || prUiClicked(f.ui, item, 0);
        if (prUiFocus(f.ui) == item)
            prUiSetTextInput(f.ui, PrRect{5, 6, 6, 20}, PrAppTextInputKind_Text);
    };
    f.frame();
    REQUIRE(desktop.opened.count() == 1);
    DesktopWindow& popupWindow = *desktop.opened[0];
    CHECK(popupWindow.desc.parent == &desktop.main);
    CHECK(popupWindow.extent.x == 100);
    CHECK(popupWindow.extent.y == 40);
    PrUiViewport viewport = prUiNodeViewport(f.ui, item);
    CHECK(viewport != kPrUiViewportMain);
    CHECK(prUiNodeViewport(f.ui, handle) == kPrUiViewportMain);
    // The compositor holds the portal's root as a content of its own, which the portal's window plays.
    PrDrawList* played = prDrawListCreate();
    prLayoutCompositorPlay(f.compositor, viewport, prAffine2Identity(), played);
    CHECK_FALSE(String::adopt(prDrawListDump(played)).isEmpty());
    prDrawListRelease(played);

    // A move that the main viewport reports over the portal's viewport hovers the item, in the portal's px.
    f.move(320, 210);
    f.frame();
    CHECK(itemHovered);
    PrUiViewport over = kPrUiViewportMain;
    PrVec2 at{};
    CHECK(prUiPointer(f.ui, &over, &at));
    CHECK(over == viewport);
    CHECK(at.x == 20.0f);
    CHECK(at.y == 10.0f);
    // The main viewport's Leave after the pointer entered the portal's leaves the hover where it is.
    f.push(PrAppEvent{.kind = PrAppEventKind_PointerLeave, .pointer = {.position = PrVec2{801, 210}}});
    f.viewport = viewport;
    f.move(30, 10);
    f.frame();
    CHECK(itemHovered);

    // A press that the handle captures in the main viewport keeps its drag in the main viewport's px, while the pointer
    // hovers the item in the other.
    f.viewport = kPrUiViewportMain;
    f.down(30, 30);
    f.frame();
    f.move(330, 215);
    f.frame();
    PrUiDrag drag{};
    CHECK(prUiDrag(f.ui, handle, 0, 0, &drag));
    CHECK(drag.position.x == 330.0f);
    CHECK(drag.position.y == 215.0f);
    CHECK(itemHovered);
    f.up(330, 215);
    f.frame();
    CHECK_FALSE(itemClicked);

    // A click that the portal's viewport reports reaches the item, which takes the focus. The caret of its text is in
    // the portal's window.
    f.viewport = viewport;
    f.press(20, 10);
    f.frame();
    CHECK(itemClicked);
    f.frame();
    PrAppOutput output = prUiOutput(f.ui);
    CHECK(output.hasTextInput);
    CHECK(output.textInputWindow == &popupWindow);
    CHECK(output.textInput.left == 5.0f);
    prUiSetWindow(f.ui, nullptr);
}

TEST_CASE("a popup in a viewport of its own has scrollbars that the pointer hovers and drags, from any viewport") {
    TestDesktop desktop;
    UiFixture f;
    f.preferences.scrollbarsTakeSpace = true;
    prUiSetWindow(f.ui, &desktop.main);
    PrLayoutNode scroller = kPrLayoutNodeNone;
    PrLayoutNode content = kPrLayoutNodeNone;
    f.build = [&] {
        PrUiPortalDesc popup{.kind = PrUiPortalKind_Popup, .placement = {.anchor = PrRect{10, 10, 60, 60}}};
        PrLayoutNode portal = prUiPortal(f.ui, prHashString("menu", 0), &popup, 0);
        // The popup's scroller is in its flow, below a header of 20 px, which sizes the popup's viewport.
        f.block(portal, 200, 20, 0);
        PrLayoutBoxStyle b = prLayoutBoxStyleDefault();
        b.display = PrLayoutDisplay_Block;
        b.width = prLayoutLengthPx(200);
        b.height = prLayoutLengthPx(200);
        b.overflowX = PrLayoutOverflow_Scroll;
        b.overflowY = PrLayoutOverflow_Scroll;
        scroller = prUiElement(f.ui, portal, 0, f.styleOf(b), PrUiFlag_Scrollable);
        content = f.block(scroller, 200, 1000, PrUiFlag_Pressable);
    };
    f.frame();
    REQUIRE(desktop.opened.count() == 1);
    CHECK(desktop.opened[0]->extent.x == 200);
    CHECK(desktop.opened[0]->extent.y == 220);
    PrUiViewport viewport = prUiNodeViewport(f.ui, scroller);
    auto offset = [&] { return prLayoutScrollVecToPxFloat(prLayoutNodeScroll(f.tree, scroller)).y; };
    // The pointer on the popup's vertical scrollbar, the right 15 px of the scroller, is over the scroller, and not its
    // content.
    f.viewport = viewport;
    f.move(100, 120);
    f.frame();
    CHECK(prUiIsHovered(f.ui, content));
    f.move(192, 30);
    f.frame();
    CHECK_FALSE(prUiIsHovered(f.ui, content));
    CHECK(prUiIsHovered(f.ui, scroller));
    // A drag of its thumb scrolls the popup, and goes on as the pointer leaves the popup for the main viewport,
    // measured in the popup's px: (492, 270) in the main viewport is (192, 70) in the popup's.
    constexpr float kPerPx = 815 / (181 - 181 * 0.185f);
    f.down(192, 30);
    f.move(192, 50);
    f.frame();
    CHECK(offset() == doctest::Approx(20 * kPerPx).epsilon(0.01));
    CHECK_FALSE(prUiIsPressed(f.ui, content, 0));
    f.viewport = kPrUiViewportMain;
    f.move(492, 270);
    f.frame();
    CHECK(offset() == doctest::Approx(40 * kPerPx).epsilon(0.01));
    f.up(492, 270);
    f.frame();
    CHECK_FALSE(prUiClicked(f.ui, content, 0));
    // A press on the main viewport, off the popup, is no scrollbar's.
    f.press(50, 50);
    f.frame();
    CHECK(offset() == doctest::Approx(40 * kPerPx).epsilon(0.01));
    // A wheel over the popup scrolls it.
    float dragged = offset();
    f.viewport = viewport;
    f.time += 1000;
    f.wheel(100, 120, 0, 60);
    f.frame();
    CHECK(offset() == doctest::Approx(dragged + 60));
    prUiSetWindow(f.ui, nullptr);
}

TEST_CASE("a popup in a viewport of its own shows an overlay scrollbar as the wheel scrolls it, and the pointer hovers it") {
    TestDesktop desktop;
    UiFixture f;
    f.preferences.scrollbarsTakeSpace = false;
    prUiSetWindow(f.ui, &desktop.main);
    PrLayoutNode scroller = kPrLayoutNodeNone;
    PrLayoutNode content = kPrLayoutNodeNone;
    f.build = [&] {
        PrUiPortalDesc popup{.kind = PrUiPortalKind_Popup, .placement = {.anchor = PrRect{10, 10, 60, 60}}};
        PrLayoutNode portal = prUiPortal(f.ui, prHashString("menu", 0), &popup, 0);
        PrLayoutBoxStyle b = prLayoutBoxStyleDefault();
        b.display = PrLayoutDisplay_Block;
        b.width = prLayoutLengthPx(200);
        b.height = prLayoutLengthPx(200);
        b.overflowX = PrLayoutOverflow_Auto;
        b.overflowY = PrLayoutOverflow_Auto;
        scroller = prUiElement(f.ui, portal, 0, f.styleOf(b), PrUiFlag_Scrollable);
        content = f.block(scroller, 200, 1000, PrUiFlag_Pressable);
    };
    f.frame();
    PrUiViewport viewport = prUiNodeViewport(f.ui, scroller);
    REQUIRE(viewport != kPrUiViewportMain);
    f.viewport = viewport;
    f.move(100, 100);
    f.wheel(100, 100, 0, 60);
    f.frame();
    CHECK(prLayoutScrollVecToPxFloat(prLayoutNodeScroll(f.tree, scroller)).y == 60);
    CHECK(prLayoutCompositorScrollbarShows(f.compositor, viewport, scroller));
    // The vertical overlay's band is the right 12 px, over the content.
    f.move(195, 100);
    f.frame();
    CHECK(prUiIsHovered(f.ui, scroller));
    CHECK_FALSE(prUiIsHovered(f.ui, content));
    prUiSetWindow(f.ui, nullptr);
}

TEST_CASE("while a portal that holds the wheel shows, a wheel scrolls only within it and the portals after it") {
    UiFixture f;
    PrLayoutNode page = kPrLayoutNodeNone;
    PrLayoutNode list = kPrLayoutNodeNone;
    PrLayoutNode sublist = kPrLayoutNodeNone;
    bool open = true;
    bool tip = false;
    f.build = [&] {
        page = f.scroller(f.root, 0, 0, 400, 400, 400, 2000);
        if (!open)
            return;
        PrUiPortalDesc menu{
            .kind = PrUiPortalKind_Popup,
            .placement = {.anchor = PrRect{10, 10, 60, 30}},
            .holdsWheel = true,
        };
        PrLayoutNode portal = prUiPortal(f.ui, prHashString("menu", 0), &menu, 0);
        list = f.scroller(portal, 0, 0, 100, 100, 100, 500);
        if (!tip)
            return;
        // A portal that opens after it, which does not hold the wheel, still scrolls, as a submenu would.
        PrUiPortalDesc after{.kind = PrUiPortalKind_Popup, .placement = {.anchor = PrRect{200, 200, 210, 210}}};
        PrLayoutNode later = prUiPortal(f.ui, prHashString("submenu", 0), &after, 0);
        sublist = f.scroller(later, 0, 0, 100, 100, 100, 500);
    };
    f.frame();
    auto offset = [&](PrLayoutNode node) { return prLayoutScrollVecToPxFloat(prLayoutNodeScroll(f.tree, node)).y; };
    PrRect box = prLayoutRectToPx(prLayoutNodeBounds(f.tree, list, PrLayoutCoordinates_Viewport));
    // A wheel over the page, outside the portal, scrolls nothing.
    f.move(300, 300);
    f.wheel(300, 300, 0, 60);
    f.frame();
    CHECK(offset(page) == 0);
    // A wheel over the portal scrolls its list.
    f.time += 1000;
    f.move(box.left + 20, box.top + 20);
    f.wheel(box.left + 20, box.top + 20, 0, 60);
    f.frame();
    CHECK(offset(list) == 60);
    CHECK(offset(page) == 0);
    tip = true;
    f.frame();
    f.time += 1000;
    PrRect sub = prLayoutRectToPx(prLayoutNodeBounds(f.tree, sublist, PrLayoutCoordinates_Viewport));
    f.move(sub.left + 20, sub.top + 20);
    f.wheel(sub.left + 20, sub.top + 20, 0, 30);
    f.frame();
    CHECK(offset(sublist) == 30);
    CHECK(offset(page) == 0);
    // Once the portal closes, the page scrolls again.
    open = false;
    tip = false;
    f.frame();
    f.time += 1000;
    f.move(300, 300);
    f.wheel(300, 300, 0, 60);
    f.frame();
    CHECK(offset(page) == 60);
}

TEST_CASE("with nothing focused, a key starts at the key root, and claims below it go unheard without one") {
    UiFixture f;
    bool keyRoot = false;
    uint32_t heard = 0;
    f.build = [&] {
        PrLayoutNode app = f.box(f.root, 0, 30, 800, 570);
        if (keyRoot)
            prUiSetKeyRoot(f.ui, app);
        if (prUiKeyPressed(f.ui, app, 'P', PrAppModifierFlag_Super | PrAppModifierFlag_Shift))
            ++heard;
    };
    f.frame();
    f.key(PrAppKey('P'), PrAppModifierFlag_Super | PrAppModifierFlag_Shift);
    f.frame();
    CHECK(heard == 0);
    keyRoot = true;
    f.frame();
    f.key(PrAppKey('P'), PrAppModifierFlag_Super | PrAppModifierFlag_Shift);
    f.frame();
    CHECK(heard == 1);
}

TEST_CASE("a cancelled drag lets go of the pointer and reports itself cancelled, once") {
    UiFixture f;
    PrLayoutNode handle = kPrLayoutNodeNone;
    bool cancel = false;
    PrUiDrag drag{};
    bool dragging = false;
    f.build = [&] {
        handle = f.box(f.root, 0, 0, 100, 100, PrUiFlag_Pressable);
        if (cancel)
            prUiCancelDrag(f.ui, handle);
        cancel = false;
        dragging = prUiDrag(f.ui, handle, 0, 3, &drag);
    };
    f.frame();
    f.down(50, 50);
    f.frame();
    f.move(80, 50);
    f.frame();
    REQUIRE(dragging);
    CHECK(drag.active);
    cancel = true;
    f.frame();
    CHECK(dragging);
    CHECK(drag.cancelled);
    CHECK_FALSE(drag.active);
    CHECK_FALSE(prUiIsPressed(f.ui, handle, 0));
    // The pointer that moves on, and the release, reach no drag.
    f.move(90, 50);
    f.frame();
    CHECK_FALSE(dragging);
    f.up(90, 50);
    f.frame();
    CHECK_FALSE(dragging);
}

TEST_CASE("a node knows that a press of one of its descendants is held, and no other node does") {
    UiFixture f;
    PrLayoutNode panel = kPrLayoutNodeNone;
    PrLayoutNode handle = kPrLayoutNodeNone;
    PrLayoutNode other = kPrLayoutNodeNone;
    f.build = [&] {
        panel = f.box(f.root, 0, 0, 200, 200);
        handle = f.box(panel, 10, 10, 50, 50, PrUiFlag_Pressable);
        other = f.box(f.root, 300, 0, 50, 50);
    };
    f.frame();
    f.down(20, 20);
    f.frame();
    CHECK(prUiIsPressWithin(f.ui, panel, 0));
    CHECK(prUiIsPressWithin(f.ui, handle, 0));
    CHECK_FALSE(prUiIsPressed(f.ui, panel, 0));
    CHECK_FALSE(prUiIsPressWithin(f.ui, other, 0));
    CHECK_FALSE(prUiIsPressWithin(f.ui, panel, 1));
    f.up(20, 20);
    f.frame();
    CHECK_FALSE(prUiIsPressWithin(f.ui, panel, 0));
}

TEST_CASE("a press on a modal dialog's cover leaves focus where it is, and a press in the dialog moves it") {
    UiFixture f;
    PrLayoutNode button = kPrLayoutNodeNone;
    f.build = [&] {
        f.box(f.root, 0, 0, 800, 600, PrUiFlag_Focusable);
        PrUiPortalDesc desc{.kind = PrUiPortalKind_Dialog, .modal = true};
        PrLayoutNode dialog = prUiPortal(f.ui, prHashString("dialog", 0), &desc, 0);
        button = f.block(dialog, 200, 50, PrUiFlag_Focusable);
        f.block(dialog, 200, 50);
    };
    // The dialog is centered: 200 by 100 px at 300, 250, with the button above the plain block.
    f.frame();
    f.frame();
    f.down(400, 275);
    f.up(400, 275);
    f.frame();
    REQUIRE(prUiFocus(f.ui) == button);
    f.down(20, 20);
    f.up(20, 20);
    f.frame();
    CHECK(prUiFocus(f.ui) == button);
    f.down(400, 325);
    f.up(400, 325);
    f.frame();
    CHECK(prUiFocus(f.ui) == kPrLayoutNodeNone);
}

TEST_CASE("a control reports its gestures to the nearest sink above it, and a null sink passes them nowhere") {
    UiFixture f;
    Reports outer;
    Reports inner;
    PrLayoutNode controls[4] = {};
    f.build = [&] {
        PrLayoutNode panel = f.box(f.root, 0, 0, 400, 400);
        prUiSetEditSink(f.ui, panel, Reports::record, &outer);
        PrLayoutNode group = f.box(panel, 0, 0, 200, 200);
        prUiSetEditSink(f.ui, group, Reports::record, &inner);
        PrLayoutNode quiet = f.box(panel, 200, 0, 200, 200);
        prUiSetEditSink(f.ui, quiet, nullptr, nullptr);
        controls[0] = f.box(panel, 0, 300, 10, 10);
        controls[1] = f.box(group, 0, 0, 10, 10);
        controls[2] = f.box(quiet, 0, 0, 10, 10);
        controls[3] = f.box(f.root, 500, 0, 10, 10);
        for (PrLayoutNode control : controls)
            prUiEdit(f.ui, control, PrUiEditPhase_Commit);
    };
    f.frame(1000.0 / 60, 1);
    REQUIRE(outer.seen.count() == 1);
    CHECK(outer.seen[0].control == controls[0]);
    REQUIRE(inner.seen.count() == 1);
    CHECK(inner.seen[0].control == controls[1]);
}

TEST_CASE("records are found by place in the round and groups by recipe, apart for each owner") {
    UiFixture f;
    Maker a;
    Maker b;
    PrLayoutStyleIndex styles[3] = {};
    f.build = [&] {
        Maker* owners[3] = {&a, &b, &a};
        for (uint32_t i = 0; i < 3; ++i) {
            styles[i] = widthStyle(f.ui, *owners[i], 40);
            prUiElement(f.ui, f.root, 0, styles[i], 0);
        }
    };
    f.frame(1000.0 / 60, 1);
    // One owner's recipe makes its group once, wherever it is looked up, and another owner's makes its own.
    CHECK(a.made == 1);
    CHECK(b.made == 1);
    CHECK(styles[0] == styles[2]);
    CHECK(prLayoutStyleRecord(f.tree, styles[0]).groups[PrLayoutGroup_Box] !=
        prLayoutStyleRecord(f.tree, styles[1]).groups[PrLayoutGroup_Box]);
    // The first frame has no committed tree to place its lookups by, so the record cache keeps them from the second.
    PrLayoutStyleIndex before[3] = {styles[0], styles[1], styles[2]};
    f.frame(1000.0 / 60, 1);
    uint32_t missed = a.missed + b.missed;
    f.frame(1000.0 / 60, 1);
    CHECK(a.missed + b.missed == missed);
    for (uint32_t i = 0; i < 3; ++i)
        CHECK(styles[i] == before[i]);
    // Forgetting an owner releases what it made, and its next lookups make them again.
    prUiForget(f.ui, &a);
    f.frame(1000.0 / 60, 1);
    CHECK(a.made == 2);
    CHECK(b.made == 1);
}

TEST_CASE("a key that a frame gives twice is outlined on both nodes in the next frame, and the outlines go with it") {
    UiFixture f;
    f.allowsDuplicates = true;
    bool twice = true;
    PrLayoutNode rows[2] = {};
    f.build = [&] {
        PrUiKey key = prHashString("row", 0);
        rows[0] = f.box(f.root, 0, 0, 100, 20, 0, key);
        rows[1] = f.box(f.root, 0, 30, 100, 20, 0, twice ? key : 0);
    };
    // The outlines are the children of the overlay, which is the root's child other than the rows, if there is one.
    auto outlines = [&] {
        uint32_t count = 0;
        for (PrLayoutNode layer = prLayoutNodeFirstChild(f.tree, f.root); layer != kPrLayoutNodeNone;
                layer = prLayoutNodeNextSibling(f.tree, layer)) {
            if (layer == rows[0] || layer == rows[1])
                continue;
            for (PrLayoutNode n = prLayoutNodeFirstChild(f.tree, layer); n != kPrLayoutNodeNone;
                    n = prLayoutNodeNextSibling(f.tree, n))
                ++count;
        }
        return count;
    };
    f.frame();
    f.frame();
    CHECK(outlines() == 2);
    twice = false;
    f.frame();
    f.frame();
    CHECK(outlines() == 0);
}

TEST_CASE("a kept subtree keeps its flags and its claims, and input that reaches it builds it again") {
    UiFixture f;
    PrLayoutNode button = kPrLayoutNodeNone;
    uint32_t builds = 0;
    uint32_t clicks = 0;
    uint32_t keys = 0;
    f.build = [&] {
        PrLayoutNode panel = f.box(f.root, 0, 0, 200, 200, PrUiFlag_Focusable);
        if (prUiKeep(f.ui, panel))
            return;
        ++builds;
        prUiTrackBegin(f.ui, panel, nullptr, nullptr);
        button = f.box(panel, 10, 10, 50, 20, PrUiFlag_Pressable | PrUiFlag_Focusable);
        clicks += prUiActivated(f.ui, button) ? 1 : 0;
        keys += prUiKeyPressed(f.ui, panel, PrAppKey_Escape, 0) ? 1 : 0;
        prUiTrackEnd(f.ui, panel);
    };
    f.frame();
    f.frame();
    f.frame();
    CHECK(builds == 1);
    CHECK(prLayoutNodeIsValid(f.tree, button));

    // The press reaches the kept button, which takes it, so the round that routes it builds the panel.
    f.press(20, 20);
    f.frame();
    CHECK(clicks == 1);
    CHECK(prUiFocus(f.ui) == button);
    f.move(400, 400);
    f.frame();
    uint32_t settled = builds;
    f.frame();
    CHECK(builds == settled);

    // The panel's claim, kept, still takes the key from the focused button inside it.
    f.key(PrAppKey_Escape);
    f.frame();
    CHECK(keys == 1);
}

TEST_CASE("a kept subtree that asked whether a node is hovered builds again as hover comes and goes, not as it moves") {
    UiFixture f;
    PrLayoutNode button = kPrLayoutNodeNone;
    uint32_t builds = 0;
    bool hovered = false;
    f.build = [&] {
        PrLayoutNode panel = f.box(f.root, 0, 0, 200, 200);
        if (prUiKeep(f.ui, panel))
            return;
        ++builds;
        prUiTrackBegin(f.ui, panel, nullptr, nullptr);
        button = f.box(panel, 10, 10, 100, 40, PrUiFlag_Pressable);
        hovered = prUiIsHovered(f.ui, button) && !prUiClicked(f.ui, panel, 0);
        prUiTrackEnd(f.ui, panel);
    };
    f.frame();
    f.frame();
    CHECK(builds == 1);
    f.move(20, 20);
    f.frame();
    CHECK(hovered);
    uint32_t entered = builds;
    // The pointer moves within the button, and over the panel around it, and nothing that the build asked changes.
    for (float x = 21; x < 30; ++x) {
        f.move(x, 20);
        f.frame();
    }
    f.move(150, 150);
    f.frame();
    CHECK(!hovered);
    uint32_t left = builds;
    CHECK(left == entered + 1);
    f.move(160, 150);
    f.frame();
    CHECK(builds == left);
}

TEST_CASE("a kept subtree that waits for the pointer to rest on a node of it builds again when the rest is reached") {
    UiFixture f;
    uint32_t builds = 0;
    bool rested = false;
    f.build = [&] {
        PrLayoutNode panel = f.box(f.root, 0, 0, 200, 200);
        if (prUiKeep(f.ui, panel))
            return;
        ++builds;
        prUiTrackBegin(f.ui, panel, nullptr, nullptr);
        PrLayoutNode anchor = f.box(panel, 10, 10, 100, 40);
        rested = prUiIsHoveredFor(f.ui, anchor, 500);
        prUiTrackEnd(f.ui, panel);
    };
    f.frame();
    f.frame();
    f.move(20, 20);
    f.frame();
    uint32_t entered = builds;
    // The frames of the wait keep the subtree, and the one at its end builds it.
    f.frame(100);
    f.frame(100);
    CHECK(builds == entered);
    CHECK(!rested);
    f.frame(400);
    CHECK(rested);
    CHECK(builds == entered + 1);
    f.frame(100);
    CHECK(builds == entered + 1);
}

TEST_CASE("a kept subtree that reads a node's events builds again as the pointer moves over the node") {
    UiFixture f;
    uint32_t builds = 0;
    uint32_t moves = 0;
    f.build = [&] {
        PrLayoutNode panel = f.box(f.root, 0, 0, 200, 200);
        if (prUiKeep(f.ui, panel))
            return;
        ++builds;
        prUiTrackBegin(f.ui, panel, nullptr, nullptr);
        PrLayoutNode canvas = f.box(panel, 10, 10, 100, 100);
        PrUiEvents events = prUiEvents(f.ui, canvas);
        for (uint32_t i = 0; i < events.count; ++i)
            moves += events.events[i].kind == PrAppEventKind_PointerMove ? 1 : 0;
        prUiTrackEnd(f.ui, panel);
    };
    f.frame();
    f.move(20, 20);
    f.frame();
    f.move(30, 20);
    f.frame();
    f.move(40, 20);
    f.frame();
    CHECK(moves == 3);
}

TEST_CASE("a kept subtree that asked about a scroll container of it is kept as the wheel scrolls the container") {
    UiFixture f;
    uint32_t builds = 0;
    PrLayoutNode scroller = kPrLayoutNodeNone;
    f.build = [&] {
        PrLayoutNode panel = f.box(f.root, 0, 0, 300, 300);
        if (prUiKeep(f.ui, panel))
            return;
        ++builds;
        prUiTrackBegin(f.ui, panel, nullptr, nullptr);
        scroller = f.scroller(panel, 0, 0, 200, 200, 200, 1000);
        (void)prUiIsHovered(f.ui, scroller);
        prUiTrackEnd(f.ui, panel);
    };
    f.frame();
    f.move(50, 50);
    f.frame();
    uint32_t built = builds;
    f.wheel(50, 50, 0, 60);
    f.frame();
    f.time += 1000;
    f.wheel(50, 50, 0, 60);
    f.frame();
    CHECK(prLayoutNodeScroll(f.tree, scroller).y == prLayoutUnitFromPx(120).raw);
    CHECK(builds == built);
}

TEST_CASE("a kept subtree keeps the portal that a node of it owns, and builds again as the portal's content changes") {
    UiFixture f;
    uint32_t builds = 0;
    PrLayoutNode item = kPrLayoutNodeNone;
    bool hovered = false;
    f.build = [&] {
        PrLayoutNode panel = f.box(f.root, 0, 0, 400, 400);
        if (prUiKeep(f.ui, panel))
            return;
        ++builds;
        prUiTrackBegin(f.ui, panel, nullptr, nullptr);
        PrLayoutNode trigger = f.box(panel, 0, 0, 100, 30);
        PrUiPortalDesc desc{
            .kind = PrUiPortalKind_Popup,
            .placement = {.side = PrAppPopupSide_Below, .align = PrAppPopupAlign_Start},
            .anchor = trigger,
            .owner = trigger,
        };
        item = f.block(prUiPortal(f.ui, prHashString("menu", 0), &desc, 0), 200, 100);
        hovered = prUiIsHovered(f.ui, item);
        prUiTrackEnd(f.ui, panel);
    };
    f.frame();
    f.frame();
    uint32_t built = builds;
    f.frame();
    f.frame();
    CHECK(builds == built);
    PrRect r = prLayoutRectToPx(prLayoutNodeBounds(f.tree, item, PrLayoutCoordinates_Viewport));
    CHECK(r.left == 0.0f);
    CHECK(r.top == 30.0f);

    // The pointer reaches the portal's content, whose hover the build asked about.
    f.move(50, 80);
    f.frame();
    CHECK(hovered);
    CHECK(builds == built + 1);
}

TEST_CASE("a tracked build that creates a portal that no node of it owns is built again in each round") {
    UiFixture f;
    uint32_t builds = 0;
    bool owned = false;
    f.build = [&] {
        PrLayoutNode outside = f.box(f.root, 300, 0, 50, 30);
        PrLayoutNode panel = f.box(f.root, 0, 0, 200, 200);
        if (prUiKeep(f.ui, panel))
            return;
        ++builds;
        prUiTrackBegin(f.ui, panel, nullptr, nullptr);
        PrUiPortalDesc desc{
            .kind = PrUiPortalKind_Popup,
            .anchor = outside,
            .owner = owned ? outside : kPrLayoutNodeNone,
        };
        f.block(prUiPortal(f.ui, prHashString("tip", 0), &desc, 0), 50, 20);
        prUiTrackEnd(f.ui, panel);
    };
    f.frame();
    f.frame();
    CHECK(builds == 2);
    owned = true;
    f.frame();
    f.frame();
    CHECK(builds == 4);
}

TEST_CASE("a popup against a node follows the node in the frame that moves it") {
    UiFixture f;
    float x = 20;
    PrLayoutNode shown = kPrLayoutNodeNone;
    f.build = [&] {
        PrLayoutNode trigger = f.box(f.root, x, 40, 80, 30);
        PrUiPortalDesc desc{
            .kind = PrUiPortalKind_Popup,
            .placement = {.side = PrAppPopupSide_Below, .align = PrAppPopupAlign_Start, .gap = 4},
            .anchor = trigger,
            .owner = trigger,
        };
        shown = f.block(prUiPortal(f.ui, prHashString("popup", 0), &desc, 0), 120, 60);
    };
    f.frame();
    PrRect r = prLayoutRectToPx(prLayoutNodeBounds(f.tree, shown, PrLayoutCoordinates_Viewport));
    CHECK(r.left == 20.0f);
    CHECK(r.top == 74.0f);
    x = 200;
    f.frame();
    r = prLayoutRectToPx(prLayoutNodeBounds(f.tree, shown, PrLayoutCoordinates_Viewport));
    CHECK(r.left == 200.0f);
    CHECK(r.top == 74.0f);
}

TEST_CASE("a kept subtree that reads the wheel that a node of it takes builds again as the wheel turns") {
    UiFixture f;
    float taken = 0;
    f.build = [&] {
        PrLayoutNode panel = f.box(f.root, 0, 0, 300, 300);
        if (prUiKeep(f.ui, panel))
            return;
        prUiTrackBegin(f.ui, panel, nullptr, nullptr);
        PrLayoutNode dial = f.box(panel, 0, 0, 100, 100, PrUiFlag_WheelY);
        PrVec2 wheel{};
        if (prUiWheel(f.ui, dial, &wheel))
            taken += wheel.y;
        prUiTrackEnd(f.ui, panel);
    };
    f.frame();
    f.wheel(50, 50, 0, 20);
    f.frame();
    f.time += 1000;
    f.wheel(50, 50, 0, 30);
    f.frame();
    CHECK(taken == 50);
}

TEST_CASE("a kept subtree builds again once a context that it read from above it changes") {
    static const char kOwner = 0;
    UiFixture f;
    uint32_t builds = 0;
    int value = 1;
    int seen = 0;
    f.build = [&] {
        PrLayoutNode outer = f.box(f.root, 0, 0, 200, 200);
        *static_cast<int*>(prUiProvide(f.ui, outer, &kOwner, 1, sizeof(int))) = value;
        PrLayoutNode inner = f.box(outer, 0, 0, 100, 100);
        if (prUiKeep(f.ui, inner))
            return;
        ++builds;
        prUiTrackBegin(f.ui, inner, nullptr, nullptr);
        PrLayoutNode leaf = f.box(inner, 0, 0, 10, 10);
        seen = *static_cast<const int*>(prUiContext(f.ui, leaf, &kOwner, 1, nullptr));
        prUiTrackEnd(f.ui, inner);
    };
    f.frame();
    f.frame();
    CHECK(builds == 1);
    value = 2;
    f.frame();
    CHECK(builds == 2);
    CHECK(seen == 2);
    f.frame();
    CHECK(builds == 2);
}

TEST_CASE("a subtree whose build created under the overlay is not kept") {
    UiFixture f;
    uint32_t builds = 0;
    f.build = [&] {
        PrLayoutNode panel = f.box(f.root, 0, 0, 200, 200);
        if (prUiKeep(f.ui, panel))
            return;
        ++builds;
        prUiTrackBegin(f.ui, panel, nullptr, nullptr);
        f.box(prUiOverlay(f.ui), 0, 0, 10, 10);
        prUiTrackEnd(f.ui, panel);
    };
    f.frame();
    f.frame();
    CHECK(builds == 2);
}

TEST_CASE("a subtree whose build read how long the pointer has rested on a node of it is not kept while it rests") {
    UiFixture f;
    uint32_t builds = 0;
    f.build = [&] {
        PrLayoutNode tip = f.box(f.root, 0, 0, 100, 50);
        if (prUiKeep(f.ui, tip))
            return;
        ++builds;
        prUiTrackBegin(f.ui, tip, nullptr, nullptr);
        PrLayoutNode anchor = f.box(tip, 0, 0, 50, 50);
        f.box(tip, 60, 0, 10, prUiHoverMilliseconds(f.ui, anchor) > 500 ? 20 : 10);
        prUiTrackEnd(f.ui, tip);
    };
    f.frame();
    f.frame();
    CHECK(builds == 1);
    // While the pointer rests on the anchor, each round builds the subtree, which reads the time.
    f.move(10, 10);
    f.frame(250);
    uint32_t resting = builds;
    f.frame(250);
    f.frame(250);
    CHECK(builds >= resting + 2);
    // Once the pointer leaves, the build that saw it leave reads no time, and the next round keeps what it built.
    f.move(400, 400);
    f.frame();
    uint32_t settled = builds;
    f.frame();
    CHECK(builds == settled);
}

TEST_CASE("a subtree whose build read the state of a node outside it, the pointer or the focus is kept as they change") {
    UiFixture f;
    uint32_t builds = 0;
    PrLayoutNode anchor = kPrLayoutNodeNone;
    f.build = [&] {
        anchor = f.box(f.root, 0, 0, 50, 50, PrUiFlag_Focusable);
        PrLayoutNode panel = f.box(f.root, 100, 0, 50, 50);
        if (prUiKeep(f.ui, panel))
            return;
        ++builds;
        prUiTrackBegin(f.ui, panel, nullptr, nullptr);
        PrVec2 pointer;
        prUiPointer(f.ui, nullptr, &pointer);
        bool shown = prUiIsHovered(f.ui, anchor) || prUiHoverMilliseconds(f.ui, anchor) > 0 || prUiFocus(f.ui) == anchor;
        f.box(panel, 0, 0, 10, shown ? 20 : 10);
        prUiTrackEnd(f.ui, panel);
    };
    f.frame();
    f.frame();
    CHECK(builds == 1);
    // What the build read from outside its subtree is its inputs' to hold, so nothing that changes it builds it again.
    f.move(10, 10);
    f.frame(250);
    f.frame(250);
    f.press(10, 10);
    f.frame();
    CHECK(prUiFocus(f.ui) == anchor);
    f.move(400, 400);
    f.frame();
    CHECK(builds == 1);
}

TEST_CASE("a subtree whose build signaled its own node is built again in each round") {
    static const char kOwner = 0;
    UiFixture f;
    uint32_t builds = 0;
    bool signaled = false;
    f.build = [&] {
        PrLayoutNode panel = f.box(f.root, 0, 0, 200, 50);
        if (!prUiKeep(f.ui, panel)) {
            ++builds;
            prUiTrackBegin(f.ui, panel, nullptr, nullptr);
            f.box(panel, 0, 0, 10, 10);
            prUiSignal(f.ui, panel, &kOwner, 1);
            prUiTrackEnd(f.ui, panel);
        }
        signaled = prUiSignaled(f.ui, panel, &kOwner, 1);
    };
    f.frame();
    f.frame();
    CHECK(builds == 2);
    CHECK(signaled);
}

TEST_CASE("a kept subtree builds again only the tracked builds inside it that changed, each in its place") {
    PartsScene s;
    s.f.frame();
    s.f.frame();
    CHECK(s.panelBuilds == 1);
    // The pointer comes over the second row, which alone builds again, and then leaves it.
    s.f.move(5, 45);
    s.f.frame();
    CHECK(s.panelBuilds == 1);
    CHECK(s.rowBuilds[0] == 1);
    CHECK(s.rowBuilds[1] == 2);
    CHECK(s.rowBuilds[2] == 1);
    CHECK(prLayoutNodeBounds(s.f.tree, s.leaves[1], PrLayoutCoordinates_Viewport).right.raw ==
        prLayoutVecFromPx(PrVec2{20, 0}).x.raw);
    s.f.move(400, 400);
    s.f.frame();
    s.f.frame();
    CHECK(s.panelBuilds == 1);
    CHECK(s.rowBuilds[1] == 3);
    CHECK(s.rowBuilds[0] == 1);
    CHECK(prLayoutTreeVerify(s.f.tree, nullptr));
}

TEST_CASE("a kept subtree builds again whole if its build read a part, provided a context, or a part cannot build") {
    for (uint32_t which = 0; which < 3; ++which) {
        PartsScene s;
        s.readsLeaf = which == 0;
        s.provides = which == 1;
        s.rebuildable = which != 2;
        s.f.frame();
        s.f.frame();
        CHECK(s.panelBuilds == 1);
        s.f.move(5, 45);
        s.f.frame();
        CHECK(s.panelBuilds == 2);
    }
}

TEST_CASE("a memo is kept while its inputs' bytes are unchanged, text after its struct included, and built otherwise") {
    MemoScene s;
    s.f.frame();
    s.f.frame();
    CHECK(s.panelBuilds == 1);
    CHECK(s.rowBuilds == 3);
    CHECK(prLayoutTreeStats(s.f.tree).frameNodesKept != 0);
    // The title is part of the inputs, so a change of it builds the panel again, and its rows are kept.
    s.title = "items";
    s.f.frame();
    CHECK(s.panelBuilds == 2);
    CHECK(s.rowBuilds == 3);
    s.rows = 4;
    s.f.frame();
    CHECK(s.panelBuilds == 3);
    CHECK(s.rowBuilds == 4);
    CHECK(prLayoutTreeVerify(s.f.tree, nullptr));
}

TEST_CASE("input that reaches a memo inside a kept one builds it alone, from the copy of its inputs") {
    MemoScene s;
    s.f.frame();
    s.f.frame();
    s.f.move(10, 45);
    s.f.frame();
    CHECK(s.panelBuilds == 1);
    CHECK(s.rowBuilds == 4);
    CHECK(prLayoutRectToPx(prLayoutNodeBounds(s.f.tree, s.rowNodes[1], PrLayoutCoordinates_Viewport)).right == 200);
    CHECK(prLayoutTreeVerify(s.f.tree, nullptr));
}

TEST_CASE("a memo writes its result as it builds, and a kept memo leaves the caller's") {
    UiFixture f;
    // The build writes 1 for a click and 2 for none, and the caller gives 0, so that a kept memo's result shows.
    static constexpr PrUiMemoType kButton{
        .build = [](void*, PrUi* ui, PrLayoutNode root, const void*, void* result) {
            PrLayoutBoxStyle b = prLayoutBoxStyleDefault();
            b.display = PrLayoutDisplay_Block;
            b.width = prLayoutLengthPx(50);
            b.height = prLayoutLengthPx(20);
            PrLayoutStyle record = prLayoutStyleDefault();
            record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(prUiTree(ui), &b);
            prLayoutTreeFrameSetStyle(prUiTree(ui), root, prLayoutStyleIntern(prUiTree(ui), &record));
            prUiSetFlags(ui, root, PrUiFlag_Pressable);
            *static_cast<uint32_t*>(result) = prUiClicked(ui, root, 0) ? 1 : 2;
        },
    };
    uint32_t last = 0;
    bool clicked = false;
    f.build = [&] {
        uint32_t none = 0;
        last = 0;
        PrUiMemoDesc desc{.type = &kButton, .inputs = &none, .size = 4, .result = &last};
        prUiMemo(f.ui, f.root, &desc);
        clicked = clicked || last == 1;
    };
    f.frame();
    CHECK(last == 2);
    f.frame();
    CHECK(last == 0);
    f.press(10, 10);
    f.frame();
    CHECK(clicked);
}

TEST_CASE("a context menu is asked of the nearest node around the press or the focus that offers one") {
    UiFixture f;
    PrLayoutNode host = kPrLayoutNodeNone;
    PrLayoutNode item = kPrLayoutNodeNone;
    PrLayoutNode outside = kPrLayoutNodeNone;
    bool asked = false;
    PrUiMenuRequest request{};
    f.build = [&] {
        host = f.box(f.root, 0, 0, 300, 200, PrUiFlag_ContextMenu);
        item = f.box(host, 10, 10, 80, 30, PrUiFlag_Pressable | PrUiFlag_Focusable);
        PrSemanticNodeDesc button = prSemanticNodeDescDefault(PrSemanticRole_Button);
        prUiSetSemantics(f.ui, item, &button);
        outside = f.box(f.root, 0, 300, 80, 30, PrUiFlag_Pressable | PrUiFlag_Focusable);
        // Only the round that routes the request sees it, so the frame gathers it.
        asked = prUiMenuRequested(f.ui, host, &request) || asked;
    };
    auto frame = [&] {
        asked = false;
        f.frame();
    };
    frame();
    // A secondary press on a part of the host asks at the pointer.
    f.press(40, 20, 1);
    frame();
    CHECK(asked);
    CHECK(request.anchor.left == 40);
    CHECK(request.anchor.top == 20);
    frame();
    CHECK(!asked);
    // A press beside every node that offers one asks nothing.
    f.press(40, 310, 1);
    frame();
    CHECK(!asked);
    // The Menu key and Shift+F10 ask for the focused node's, against its bounds.
    prUiSetFocus(f.ui, item);
    frame();
    f.key(PrAppKey_ContextMenu);
    frame();
    CHECK(asked);
    CHECK(request.anchor.left == 10);
    CHECK(request.anchor.bottom == 40);
    f.key(PrAppKey_F10, PrAppModifierFlag_Shift);
    frame();
    CHECK(asked);
    f.key(PrAppKey_F10);
    frame();
    CHECK(!asked);
    // An assistive technology's action asks it of the node.
    CHECK(prUiSemanticAct(f.ui, prUiSemanticId(f.ui, item), PrSemanticActionFlag_ShowMenu, ""));
    frame();
    CHECK(asked);
    // A primary press with Control asks for a context menu, and presses nothing, where the platform makes it a context
    // click; elsewhere it presses as any primary press does.
    bool clicked = false;
    f.build = [&] {
        host = f.box(f.root, 0, 0, 300, 200, PrUiFlag_ContextMenu);
        item = f.box(host, 10, 10, 80, 30, PrUiFlag_Pressable);
        asked = prUiMenuRequested(f.ui, host, &request) || asked;
        clicked = clicked || prUiClicked(f.ui, item, 0);
    };
    frame();
    asked = false;
    f.push(PrAppEvent{
        .kind = PrAppEventKind_PointerDown,
        .modifiers = PrAppModifierFlag_Control,
        .pointer = {.position = PrVec2{40, 20}, .button = 0},
    });
    f.up(40, 20);
    frame();
    bool contextClick = prAppContextClick(PrAppModifierFlag_Control);
    CHECK(asked == contextClick);
    CHECK(clicked == !contextClick);
}

TEST_CASE("a node knows when a node within it, or in a portal that one owns, is activated") {
    UiFixture f;
    PrLayoutNode menu = kPrLayoutNodeNone;
    PrLayoutNode item = kPrLayoutNodeNone;
    PrLayoutNode off = kPrLayoutNodeNone;
    PrLayoutNode sub = kPrLayoutNodeNone;
    bool activated = false;
    f.build = [&] {
        menu = f.box(f.root, 0, 0, 200, 200);
        // Only the round that routes the activation sees it, so the frame gathers it.
        activated = prUiActivatedWithin(f.ui, menu) || activated;
        item = f.box(menu, 10, 10, 80, 30, PrUiFlag_Pressable | PrUiFlag_Focusable);
        off = f.box(menu, 10, 50, 80, 30, PrUiFlag_Pressable | PrUiFlag_Disabled);
        PrUiPortalDesc desc{
            .kind = PrUiPortalKind_Popup,
            .placement = {.anchor = PrRect{100, 10, 180, 40}, .side = PrAppPopupSide_After},
            .owner = item,
        };
        PrLayoutNode portal = prUiPortal(f.ui, 1, &desc, 0);
        sub = f.box(portal, 0, 0, 80, 30, PrUiFlag_Pressable);
    };
    auto frame = [&] {
        activated = false;
        f.frame();
    };
    frame();
    frame();
    CHECK(!activated);
    f.press(40, 20);
    frame();
    CHECK(activated);
    frame();
    CHECK(!activated);
    // A disabled node is never activated.
    f.press(40, 60);
    frame();
    CHECK(!activated);
    prUiActivate(f.ui, sub);
    frame();
    CHECK(activated);
    prUiSetFocus(f.ui, item);
    frame();
    f.key(PrAppKey_Enter);
    frame();
    CHECK(activated);
}

TEST_CASE("a node that expands chooses nothing as it is activated, which a node it is within does not count") {
    UiFixture f;
    PrLayoutNode menu = kPrLayoutNodeNone;
    PrLayoutNode opener = kPrLayoutNodeNone;
    PrLayoutNode header = kPrLayoutNodeNone;
    bool activated = false;
    f.build = [&] {
        menu = f.box(f.root, 0, 0, 200, 200);
        activated = prUiActivatedWithin(f.ui, menu) || activated;
        // One opens a submenu, and one discloses a section.
        opener = f.box(menu, 10, 10, 80, 30, PrUiFlag_Pressable);
        PrSemanticNodeDesc item = prSemanticNodeDescDefault(PrSemanticRole_MenuItem);
        prUiSetSemantics(f.ui, opener, &item);
        prUiOpens(f.ui, opener, PrSemanticPopup_Menu, false);
        header = f.box(menu, 10, 50, 80, 30, PrUiFlag_Pressable);
        PrSemanticNodeDesc button = prSemanticNodeDescDefault(PrSemanticRole_Button);
        button.states = PrSemanticStateFlag_Expandable;
        prUiSetSemantics(f.ui, header, &button);
    };
    auto frame = [&] {
        activated = false;
        f.frame();
    };
    frame();
    f.press(40, 20);
    frame();
    CHECK(!activated);
    f.press(40, 60);
    frame();
    CHECK(!activated);
}

TEST_CASE("in a stack of modal dialogs, only the topmost takes input, and each gives focus back as it closes") {
    UiFixture f;
    uint32_t open = 0;              // the number of stacked dialogs that show
    bool menu = false;              // whether the topmost dialog's second field shows a popup
    PrLayoutNode trigger = kPrLayoutNodeNone;
    PrLayoutNode dialogs[2] = {};
    PrLayoutNode fields[2][2] = {};
    PrLayoutNode item = kPrLayoutNodeNone;
    bool outside[2] = {};
    bool escaped[2] = {};
    bool within = false;
    f.build = [&] {
        trigger = f.box(f.root, 0, 0, 50, 20, PrUiFlag_Focusable, 1);
        PrLayoutNode from = trigger;
        for (uint32_t i = 0; i < open; ++i) {
            PrUiPortalDesc desc{.kind = PrUiPortalKind_Dialog, .modal = true, .takesFocus = true, .owner = from};
            dialogs[i] = prUiPortal(f.ui, prHashString("dialog", i), &desc, 0);
            for (uint32_t j = 0; j < 2; ++j)
                fields[i][j] = f.block(dialogs[i], 100 - 20 * float(i), 20, PrUiFlag_Focusable);
            outside[i] = prUiPressedOutside(f.ui, dialogs[i], 0) || outside[i];
            escaped[i] = prUiKeyPressed(f.ui, dialogs[i], PrAppKey_Escape, 0) || escaped[i];
            from = fields[i][0];
        }
        within = open == 2 && prUiIsFocusWithin(f.ui, dialogs[0]);
        if (open == 2 && menu) {
            PrUiPortalDesc desc{
                .kind = PrUiPortalKind_Popup,
                .placement = {.anchor = PrRect{0, 500, 50, 520}},
                .owner = fields[1][1],
            };
            PrLayoutNode popup = prUiPortal(f.ui, prHashString("menu", 0), &desc, 0);
            item = f.block(popup, 50, 20, PrUiFlag_Focusable);
            f.block(popup, 50, 20, 0);
        }
    };
    auto clear = [&] {
        outside[0] = outside[1] = false;
        escaped[0] = escaped[1] = false;
    };
    f.frame();
    prUiSetFocus(f.ui, trigger);
    f.frame();
    open = 1;
    f.frame();
    f.frame();
    REQUIRE(prUiFocus(f.ui) == fields[0][0]);
    // The second dialog opens from the first's field, and takes focus, which is not within the dialog beneath it.
    open = 2;
    f.frame();
    f.frame();
    REQUIRE(prUiFocus(f.ui) == fields[1][0]);
    CHECK(!within);
    // Tab stays within the topmost dialog.
    f.key(PrAppKey_Tab);
    f.frame();
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == fields[1][0]);
    // A press within the topmost dialog is outside neither, and a press beside it, on its cover, is outside it alone:
    // the dialog beneath is inert.
    PrRect top = prLayoutRectToPx(prLayoutNodeBounds(f.tree, dialogs[1], PrLayoutCoordinates_Viewport));
    clear();
    f.press(top.left + 5, top.top + 5);
    f.frame();
    CHECK(!outside[0]);
    CHECK(!outside[1]);
    clear();
    f.press(5, 5);
    f.frame();
    CHECK(!outside[0]);
    CHECK(outside[1]);
    // A popup that a field of the topmost dialog owns is within it: a press in it focuses its item and is outside
    // neither dialog.
    menu = true;
    f.frame();
    f.frame();
    REQUIRE(item != kPrLayoutNodeNone);
    clear();
    PrRect inMenu = prLayoutRectToPx(prLayoutNodeBounds(f.tree, item, PrLayoutCoordinates_Viewport));
    f.press(inMenu.left + 5, inMenu.top + 5);
    f.frame();
    CHECK(prUiFocus(f.ui) == item);
    CHECK(!outside[0]);
    CHECK(!outside[1]);
    // A press on what takes no focus in the popup is a press in the dialog, which clears focus, and not a press on the
    // cover, which keeps it.
    f.press(inMenu.left + 5, inMenu.bottom + 5);
    f.frame();
    CHECK(prUiFocus(f.ui) == kPrLayoutNodeNone);
    menu = false;
    f.frame();
    f.frame();
    // Escape reaches the topmost dialog alone.
    prUiSetFocus(f.ui, fields[1][1]);
    f.frame();
    clear();
    f.key(PrAppKey_Escape);
    f.frame();
    CHECK(!escaped[0]);
    CHECK(escaped[1]);
    // Each dialog gives focus back to where it was as it opened.
    open = 1;
    f.frame();
    f.frame();
    CHECK(prUiFocus(f.ui) == fields[0][0]);
    open = 0;
    f.frame();
    f.frame();
    CHECK(prUiFocus(f.ui) == trigger);
}

TEST_CASE("the arrows move among the items of a portal's focus group, though what is around its owner claims them") {
    UiFixture f;
    PrLayoutNode items[2] = {};
    bool reached = false;
    bool claims = false;
    bool claimed = false;
    f.build = [&] {
        PrLayoutNode list = f.box(f.root, 0, 0, 100, 100, 0);
        PrLayoutNode owner = f.box(list, 0, 0, 100, 30, PrUiFlag_Focusable);
        reached = prUiKeyPressed(f.ui, list, PrAppKey_Down, 0) || reached;
        PrUiPortalDesc desc{
            .kind = PrUiPortalKind_Popup,
            .placement = {.anchor = PrRect{0, 0, 100, 30}},
            .owner = owner,
        };
        PrLayoutNode portal = prUiPortal(f.ui, 1, &desc, PrUiFlag_FocusGroupY);
        for (uint32_t i = 0; i < 2; ++i)
            items[i] = f.box(portal, 0, float(i) * 30, 80, 30, PrUiFlag_Focusable);
        claimed = (claims && prUiKeyPressed(f.ui, portal, PrAppKey_Down, 0)) || claimed;
    };
    f.frame();
    prUiSetFocus(f.ui, items[0]);
    f.frame();
    f.key(PrAppKey_Down);
    f.frame();
    CHECK(prUiFocus(f.ui) == items[1]);
    CHECK_FALSE(reached);
    // What the portal claims comes first.
    claims = true;
    f.frame();
    f.key(PrAppKey_Down);
    f.frame();
    CHECK(claimed);
    CHECK(prUiFocus(f.ui) == items[1]);
}

TEST_CASE("a key that a portal's content does not claim reaches its owner, unless the portal is a modal dialog") {
    UiFixture f;
    PrLayoutNode owner = kPrLayoutNodeNone;
    PrLayoutNode inside = kPrLayoutNodeNone;
    bool modal = false;
    bool reached = false;
    bool within = false;
    f.build = [&] {
        owner = f.box(f.root, 0, 0, 100, 30, PrUiFlag_Focusable);
        reached = prUiKeyPressed(f.ui, owner, PrAppKey_Tab, 0) || reached;
        // Focus is within the nodes that its keys reach.
        within = prUiIsFocusWithin(f.ui, owner) && prUiIsFocusWithin(f.ui, f.root);
        PrUiPortalDesc desc{
            .kind = PrUiPortalKind(modal ? PrUiPortalKind_Dialog : PrUiPortalKind_Popup),
            .placement = {.anchor = PrRect{0, 0, 100, 30}},
            .modal = modal,
            .owner = owner,
        };
        PrLayoutNode portal = prUiPortal(f.ui, 1, &desc, 0);
        inside = f.box(portal, 0, 0, 80, 30, PrUiFlag_Focusable);
    };
    f.frame();
    prUiSetFocus(f.ui, inside);
    f.frame();
    f.frame();
    CHECK(within);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(reached);
    reached = false;
    modal = true;
    f.frame();
    prUiSetFocus(f.ui, inside);
    f.frame();
    f.frame();
    CHECK(!within);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(!reached);
}
