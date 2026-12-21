// lib/ui's elements: their style, its inheritance and memo, their states, transitions and grids, and deferred calls.

#include "pr/draw.h"
#include "pr/draw_picture.h"
#include "pr/layout_query.h"
#include "pr/text_font.h"
#include "pr/ui_element.h"

#include "tools/harness/arimo_font.h"
#include "tools/harness/ui_fixture.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

// A fixture whose builder sets text in no font, since the tree has none.
struct ElementFixture : UiFixture {
    UiBuilder builder{{.ui = ui, .textColor = PrColor{0, 0, 1, 1}}};

    ElementFixture() = default;
    explicit ElementFixture(const PrLayoutTreeDesc& desc) : UiFixture(desc) {}

    PrLayoutStyle record(PrLayoutNode node) { return prLayoutStyleRecord(tree, prLayoutNodeStyle(tree, node)); }
    PrLayoutBoxStyle box(PrLayoutNode node) {
        return prLayoutBoxStyleRecord(tree, record(node).groups[PrLayoutGroup_Box]);
    }
    PrLayoutDecorationStyle decoration(PrLayoutNode node) {
        return prLayoutDecorationStyleRecord(tree, record(node).groups[PrLayoutGroup_Decoration]);
    }
    PrLayoutColorStyle color(PrLayoutNode node) {
        return prLayoutColorStyleRecord(tree, record(node).groups[PrLayoutGroup_Color]);
    }
    PrRect bounds(PrLayoutNode node) {
        return prLayoutRectToPx(prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Viewport));
    }
};

// An element fixture whose tree sets text in Arimo, for tests that read how text lays out.
struct TextFixture : ArimoFont, ElementFixture {
    TextFixture() : ElementFixture(treeDesc()) {}
};

float width(PrRect rect) {
    return rect.right - rect.left;
}

bool sameColor(PrColor16 a, PrColor b) {
    PrColor wide = prColorFromColor16(a);
    return wide.r == b.r && wide.g == b.g && wide.b == b.b && wide.a == b.a;
}

// How often each memo of the tests below was built.
struct Builds {
    uint32_t rows = 0;
    uint32_t panels = 0;
    uint32_t meters = 0;
    uint32_t spinners = 0;
};

// A row that shows a label and is wider while it is hovered, and reports a click.
struct TestRow {
    Builds* builds;
    uint32_t value;
    bool operator==(const TestRow&) const = default;

    struct Clicked {
        bool clicked;
    };

    Clicked build(UiBuilder& ui, UiElement root) const {
        ++builds->rows;
        root.h(20).w(root.hovered() ? 200 : 100);
        ui.div(root).w(float(value)).h(10);
        return Clicked{.clicked = root.clicked()};
    }
};

// A row that reports nothing, and is wider while it is hovered.
struct TestCell {
    Builds* builds;
    uint32_t value;
    bool operator==(const TestCell&) const = default;

    void build(UiBuilder& ui, UiElement root) const {
        ++builds->rows;
        root.h(20).w(root.hovered() ? 200 : 100);
        ui.div(root).w(float(value)).h(10);
    }
};

// A panel of rows, whose last row shows `last`. Its rows report nothing, so it depends on none of them.
struct TestPanel {
    Builds* builds;
    uint32_t last;
    bool operator==(const TestPanel&) const = default;

    void build(UiBuilder& ui, UiElement root) const {
        ++builds->panels;
        root.flexCol().w(400);
        for (uint32_t i = 0; i < 3; ++i)
            ui.memo(root, TestCell{.builds = builds, .value = i == 2 ? last : i});
    }
};

// A panel whose trigger owns a popup of two cells below it, whose content it writes to `menu`.
struct TestMenu {
    Builds* builds;
    PrLayoutNode* menu;
    bool operator==(const TestMenu&) const = default;

    void build(UiBuilder& ui, UiElement root) const {
        ++builds->panels;
        root.w(400).h(300);
        UiElement trigger = ui.div(root).w(100).h(30);
        UiElement content = ui.popup({
            .from = trigger,
            .key = 1,
            .anchor = trigger,
            .placement = {.side = PrAppPopupSide_Below, .align = PrAppPopupAlign_Start},
        });
        content.flexCol().w(200);
        *menu = content.node();
        for (uint32_t i = 0; i < 2; ++i)
            ui.memo(content, TestCell{.builds = builds, .value = i});
    }
};

// A box that fills its parent's width, and holds as many cells as fit across it at 100 px each.
struct TestMeter {
    Builds* builds;
    bool operator==(const TestMeter&) const = default;

    void build(UiBuilder& ui, UiElement root) const {
        ++builds->meters;
        root.wFull().h(10).flexRow();
        PrVec2 extent{};
        prUiExtent(ui.ui(), root, PrUiAxisFlag_X, &extent);
        for (uint32_t i = 0; i < uint32_t(extent.x / 100); ++i)
            ui.div(root).w(100).h(10);
    }
};

// A spinner that turns four times a second, in a box.
struct TestSpinner {
    Builds* builds;
    bool operator==(const TestSpinner&) const = default;

    void build(UiBuilder& ui, UiElement root) const {
        ++builds->spinners;
        ui.div(root).size(10).animateSpin(4);
    }
};

uint32_t childCount(PrLayoutTree* tree, PrLayoutNode node) {
    uint32_t count = 0;
    for (PrLayoutNode at = prLayoutNodeFirstChild(tree, node); at != kPrLayoutNodeNone;
            at = prLayoutNodeNextSibling(tree, at))
        ++count;
    return count;
}

// An object that counts the times that it is made and destroyed.
struct Counted {
    static inline uint32_t made = 0;
    static inline uint32_t destroyed = 0;
    uint32_t value = 7;

    Counted() { ++made; }
    ~Counted() { ++destroyed; }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("an element's chained calls style its node once the build creates the next element or returns") {
    ElementFixture f;
    PrLayoutNode row = kPrLayoutNodeNone;
    PrLayoutNode first = kPrLayoutNodeNone;
    PrLayoutNode last = kPrLayoutNodeNone;
    f.build = [&] {
        row = f.builder.div(f.root).flexRow().gap(10).p(5).bg(prColorFromHex(0xff0000));
        first = f.builder.div(row).w(100).h(20);
        // The last element of the build takes its style as the build returns.
        last = f.builder.div(row).size(30).rounded(4).border(2);
    };
    f.frame();
    CHECK(f.box(row).display == PrLayoutDisplay_Flex);
    CHECK(sameColor(f.decoration(row).background, PrColor{1, 0, 0, 1}));
    CHECK(f.bounds(first).left == 5);
    CHECK(width(f.bounds(first)) == 100);
    CHECK(f.bounds(last).left == 115);
    CHECK(width(f.bounds(last)) == 30);
    // A border with no color of its own takes the text's color.
    CHECK(sameColor(f.decoration(last).borderColor[PrRectSide_Top], PrColor{0, 0, 1, 1}));
}

TEST_CASE("a window's root fills the viewport, pads its content to the safe area, and lies on its background") {
    ElementFixture f;
    f.buildsRoot = true;
    f.safeArea = PrAppInsets{.top = 40, .right = 10, .bottom = 20, .left = 30};
    PrLayoutNode root = kPrLayoutNodeNone;
    PrLayoutNode content = kPrLayoutNodeNone;
    f.build = [&] {
        root = prUiBuilderWindow(f.builder.handle(), prColorFromHex(0xff0000));
        content = f.builder.div(root).h(uiFull());
    };
    f.frame();
    CHECK(f.bounds(root).right == 800);
    CHECK(f.bounds(root).bottom == 600);
    CHECK(f.bounds(content).left == 30);
    CHECK(f.bounds(content).top == 40);
    CHECK(f.bounds(content).right == 790);
    CHECK(f.bounds(content).bottom == 580);
    CHECK(sameColor(f.decoration(root).background, PrColor{1, 0, 0, 1}));

    // Over a backdrop that shows, the root has no background.
    f.backdrop = PrAppWindowBackdrop_Blur;
    f.frame();
    CHECK(f.decoration(root).background.a == 0);
}

TEST_CASE("an element's filters apply in a fixed order, each its last call's, and its blend mode and isolation group it") {
    ElementFixture f;
    PrLayoutNode filtered = kPrLayoutNodeNone;
    PrLayoutNode blended = kPrLayoutNodeNone;
    PrLayoutNode lighter = kPrLayoutNodeNone;
    PrLayoutNode plain = kPrLayoutNodeNone;
    f.build = [&] {
        filtered =
            f.builder.div(f.root).size(10).brightness(1.2f).sepia(0.25f).blur(2).hueRotate(180).sepia(0.5f).contrast(1);
        blended = f.builder.div(f.root).size(10).mixBlend(PrDrawBlendMode_Overlay).isolate();
        lighter = f.builder.div(f.root).size(10).plusLighter();
        plain = f.builder.div(f.root).size(10);
    };
    f.frame();
    auto compositing = [&](PrLayoutNode node) {
        return prLayoutCompositingStyleRecord(f.tree, f.record(node).groups[PrLayoutGroup_Compositing]);
    };
    // A contrast of 1 leaves the picture as it is, so it is no filter of the list.
    PrLayoutFilter want[] = {
        {.kind = PrLayoutFilterKind_Blur, .amount = 2},
        {.kind = PrLayoutFilterKind_Brightness, .amount = 1.2f},
        {.kind = PrLayoutFilterKind_HueRotate, .amount = prF32DegreesToRadians(180)},
        {.kind = PrLayoutFilterKind_Sepia, .amount = 0.5f},
    };
    CHECK(compositing(filtered).filter == prLayoutFilterIntern(f.tree, want, 4));
    CHECK(f.box(filtered).filtered == 1);
    CHECK(compositing(blended).blendMode == PrDrawBlendMode_Overlay);
    CHECK(compositing(blended).composite == PrDrawComposite_SourceOver);
    CHECK(compositing(blended).isolated);
    CHECK(compositing(blended).filter == kPrLayoutFilterNone);
    CHECK(compositing(lighter).composite == PrDrawComposite_PlusLighter);
    CHECK(compositing(plain).blendMode == PrDrawBlendMode_Normal);
    CHECK(!compositing(plain).isolated);
}

TEST_CASE("scrollbars take room as the user prefers, and a container that scrolls when needed shows them then") {
    ElementFixture f;
    f.preferences.scrollbarsTakeSpace = true;
    PrLayoutNode needed = kPrLayoutNodeNone;
    PrLayoutNode fits = kPrLayoutNodeNone;
    PrLayoutNode thin = kPrLayoutNodeNone;
    PrLayoutNode colored = kPrLayoutNodeNone;
    f.build = [&] {
        needed = f.builder.div(f.root).w(100).h(50).overflowYAuto();
        f.builder.div(needed).h(200);
        fits = f.builder.div(f.root).w(100).h(50).overflowYAuto();
        f.builder.div(fits).h(20);
        thin = f.builder.div(f.root).w(100).h(50).overflowYScroll().scrollbarWidth(PrLayoutScrollbarWidth_Thin);
        colored = f.builder.div(f.root).w(100).h(50).overflowYScroll().scrollbarColor(PrColor{1, 0, 0, 1}, PrColor{0, 1, 0, 1});
    };
    f.frame();
    auto port = [&](PrLayoutNode node) {
        PrLayoutScrollInfo info{};
        REQUIRE(prLayoutNodeScrollInfo(f.tree, node, &info));
        return prLayoutUnitToPx(info.portExtent.x);
    };
    CHECK(port(needed) == 85);
    CHECK(port(fits) == 100);
    CHECK(port(thin) == 89);
    PrLayoutScrollStyle scroll = prLayoutScrollStyleRecord(f.tree, f.record(colored).groups[PrLayoutGroup_Scroll]);
    CHECK(sameColor(scroll.scrollbarColors[PrLayoutScrollbarColor_Thumb], PrColor{1, 0, 0, 1}));
    CHECK(sameColor(scroll.scrollbarColors[PrLayoutScrollbarColor_Track], PrColor{0, 1, 0, 1}));
    CHECK(sameColor(scroll.scrollbarColors[PrLayoutScrollbarColor_OuterEdge], PrColor{0, 1, 0, 1}));
    // Scrollbars that show over the content take no room.
    f.preferences.scrollbarsTakeSpace = false;
    f.frame();
    CHECK(port(needed) == 100);
    CHECK(port(thin) == 100);
}

TEST_CASE("an element inherits its parent's text, and one whose style is unchanged keeps its record") {
    ElementFixture f;
    PrLayoutNode parent = kPrLayoutNodeNone;
    PrLayoutNode child = kPrLayoutNodeNone;
    PrLayoutNode plain = kPrLayoutNodeNone;
    f.build = [&] {
        parent = f.builder.div(f.root).textColor(prColorFromHex(0x00ff00));
        child = f.builder.div(parent).w(10);
        plain = f.builder.div(f.root);
    };
    f.frame();
    CHECK(sameColor(f.color(child).color, PrColor{0, 1, 0, 1}));
    CHECK(sameColor(f.color(plain).color, PrColor{0, 0, 1, 1}));
    PrLayoutStyleIndex before = prLayoutNodeStyle(f.tree, child);
    f.frame();
    CHECK(prLayoutNodeStyle(f.tree, child) == before);
}

TEST_CASE("an element's direction is its own or the one it inherits, and reading it closes the open element") {
    ElementFixture f;
    PrTextDirection plain = PrTextDirection_Rtl;
    PrTextDirection inherited = PrTextDirection_Ltr;
    PrTextDirection open = PrTextDirection_Ltr;
    PrTextDirection reset = PrTextDirection_Rtl;
    PrLayoutNode styled = kPrLayoutNodeNone;
    f.build = [&] {
        UiElement page = f.builder.div(f.root).rtl();
        UiElement child = f.builder.div(page).size(10);
        plain = f.builder.nodeDirection(f.root);
        inherited = f.builder.nodeDirection(child);
        UiElement last = f.builder.div(page).ltr();
        open = f.builder.nodeDirection(last);
        // The element is closed, and a later setter opens it again.
        last.size(20);
        styled = last;
        reset = f.builder.nodeDirection(f.builder.div(last));
    };
    f.frame();
    CHECK(plain == PrTextDirection_Ltr);
    CHECK(inherited == PrTextDirection_Rtl);
    CHECK(open == PrTextDirection_Ltr);
    CHECK(reset == PrTextDirection_Ltr);
    CHECK(width(f.bounds(styled)) == 20);
}

TEST_CASE("a popup's content inherits the direction and the text of what it opens from") {
    ElementFixture f;
    PrTextDirection direction = PrTextDirection_Ltr;
    PrLayoutNode item = kPrLayoutNodeNone;
    PrLayoutNode trigger = kPrLayoutNodeNone;
    f.build = [&] {
        UiElement page = f.builder.div(f.root).rtl().textColor(PrColor{0, 0, 1, 1});
        trigger = f.builder.div(page).size(20);
        UiElement menu = f.builder.popup({
            .from = trigger,
            .key = 1,
            .anchor = trigger,
            .placement = {.side = PrAppPopupSide_Below},
        });
        item = f.builder.div(menu).size(10);
        direction = f.builder.nodeDirection(item);
    };
    f.frame();
    CHECK(direction == PrTextDirection_Rtl);
    CHECK(sameColor(f.color(item).color, PrColor{0, 0, 1, 1}));
}

TEST_CASE("a focus group's arrows follow the direction of its text") {
    ElementFixture f;
    PrLayoutNode items[3] = {};
    f.build = [&] {
        UiElement group = f.builder.div(f.root).rtl().flexRow().focusGroup(PrUiFlag_FocusGroupX);
        for (uint32_t i = 0; i < 3; ++i)
            items[i] = f.builder.div(group).size(20).focusable();
    };
    f.frame();
    // Right to left, the first item is at the right, and Left, toward the inline end, moves to the next.
    PrRect first = f.bounds(items[0]);
    f.press((first.left + first.right) / 2, (first.top + first.bottom) / 2);
    f.frame();
    REQUIRE(prUiFocus(f.ui) == items[0]);
    f.key(PrAppKey_Left);
    f.frame();
    CHECK(prUiFocus(f.ui) == items[1]);
    f.key(PrAppKey_Right);
    f.key(PrAppKey_Right);
    f.frame();
    CHECK(prUiFocus(f.ui) == items[2]);
}

TEST_CASE("a scroll container's range is how far its content reaches past its scrollport, which the round depends on") {
    ElementFixture f;
    float content = 80;
    Array<float> read;
    f.build = [&] {
        UiElement box = f.builder.div(f.root).w(100).h(100).overflowYAuto().scrollbarWidth(PrLayoutScrollbarWidth_None);
        f.builder.div(box).h(content);
        PrVec2 range{};
        bool scrolls = prUiScrollRange(f.ui, box, PrUiAxisFlag_Y, &range);
        read.push(scrolls ? range.y : 0);
    };
    f.frame();
    CHECK(read.last() == 0);
    // Content that grows past the scrollport gives the round that reads it another, which reads the range.
    content = 250;
    read.clear();
    f.frame();
    CHECK(read == Array<float>({0, 150}));
}

TEST_CASE("content that grows in a box that scroll anchoring passes over moves what a scroll container shows") {
    for (uint32_t pass = 0; pass < 2; ++pass) {
        bool excluded = pass == 1;
        CAPTURE(excluded);
        ElementFixture f;
        float grown = 100;
        PrLayoutNode scroller = kPrLayoutNodeNone;
        f.build = [&] {
            UiElement box = f.builder.div(f.root, 1).w(100).h(100).overflowYAuto()
                .scrollbarWidth(PrLayoutScrollbarWidth_None);
            scroller = box;
            UiElement first = f.builder.div(box, 1).h(grown);
            if (excluded)
                first.overflowAnchorNone();
            f.builder.div(box, 2).h(300);
        };
        f.frame();
        prUiScrollTo(f.ui, scroller, prLayoutScrollVecFromPx(PrDVec2{0, 50}), PrUiScrollBehavior_Instant);
        f.frame();
        grown = 140;
        f.frame();
        // The box that grows is the anchor unless it is passed over, and then the box after it holds still.
        PrLayoutScrollVec offset{};
        prUiScrollTarget(f.ui, scroller, &offset);
        CHECK(prLayoutScrollVecToPx(offset).y == doctest::Approx(excluded ? 90 : 50));
    }
}

TEST_CASE("a reveal brings an element's scroll margin into view, within its container's scroll padding") {
    ElementFixture f;
    PrLayoutNode scroller = kPrLayoutNodeNone;
    PrLayoutNode item = kPrLayoutNodeNone;
    bool reveal = false;
    f.build = [&] {
        UiElement port =
            f.builder.div(f.root).w(100).h(100).overflowYScroll().scrollbarWidth(PrLayoutScrollbarWidth_None)
            .scrollP(10, PrUiSideFlag_Bottom);
        scroller = port.node();
        f.builder.div(port).h(500);
        item = f.builder.div(port).h(20).scrollM(4).node();
        f.builder.div(port).h(500);
        if (reveal) {
            prUiReveal(f.ui, item, PrUiScrollBehavior_Instant);
            reveal = false;
        }
    };
    f.frame();
    reveal = true;
    f.frame();
    // The item's bottom, 520, and its margin of 4 end where the padding of 10 begins, at 90 of the port's 100.
    CHECK(prLayoutNodeScroll(f.tree, scroller).y == prLayoutUnitFromPx(434).raw);
}

TEST_CASE("an element's hover block applies while the pointer is over it, and clicked reports a click") {
    ElementFixture f;
    PrLayoutNode button = kPrLayoutNodeNone;
    int clicks = 0;
    f.build = [&] {
        UiElement e = f.builder.div(f.root).size(50).bg(prColorFromHex(0x000000));
        e.hover([](UiElement& h) { h.bg(prColorFromHex(0xffffff)); });
        button = e;
        if (e.clicked())
            ++clicks;
    };
    f.frame();
    CHECK(sameColor(f.decoration(button).background, PrColor{0, 0, 0, 1}));
    f.move(10, 10);
    f.frame();
    CHECK(sameColor(f.decoration(button).background, PrColor{1, 1, 1, 1}));
    f.down(10, 10);
    f.up(10, 10);
    f.frame();
    CHECK(clicks == 1);
}

TEST_CASE("the pointer passes through an element with no pointer events, except a descendant that takes pointer events again") {
    ElementFixture f;
    int under = 0;
    int passed = 0;
    int taken = 0;
    f.build = [&] {
        UiElement back = f.builder.div(f.root).absolute().left(0).top(0).w(200).h(50);
        UiElement layer = f.builder.div(f.root).absolute().left(0).top(0).w(200).h(50).flexRow().pointerEventsNone();
        UiElement through = f.builder.div(layer).size(50);
        UiElement button = f.builder.div(layer).size(50).pointerEventsAuto();
        if (back.clicked())
            ++under;
        if (through.clicked())
            ++passed;
        if (button.clicked())
            ++taken;
    };
    f.frame();
    f.down(10, 10);
    f.up(10, 10);
    f.frame();
    f.down(60, 10);
    f.up(60, 10);
    f.frame();
    CHECK(under == 1);
    CHECK(passed == 0);
    CHECK(taken == 1);
}

TEST_CASE("a hover shortcut applies its property while the pointer is over the element") {
    ElementFixture f;
    PrLayoutNode button = kPrLayoutNodeNone;
    f.build = [&] { button =
        f.builder.div(f.root).size(50).bg(prColorFromHex(0x000000)).hoverBg(prColorFromHex(0xff0000)); };
    f.frame();
    CHECK(sameColor(f.decoration(button).background, PrColor{0, 0, 0, 1}));
    f.move(10, 10);
    f.frame();
    CHECK(sameColor(f.decoration(button).background, PrColor{1, 0, 0, 1}));
}

TEST_CASE("an element styled after the next element is created opens again, and keeps the style it had") {
    ElementFixture f;
    PrLayoutNode first = kPrLayoutNodeNone;
    PrLayoutNode second = kPrLayoutNodeNone;
    f.build = [&] {
        UiElement a = f.builder.div(f.root).w(30).h(10);
        first = a;
        UiElement b = f.builder.div(f.root).w(40).h(10);
        second = b;
        a.bg(prColorFromHex(0x00ff00)).text("x");
        b.h(20);
    };
    f.frame();
    CHECK(sameColor(f.decoration(first).background, PrColor{0, 1, 0, 1}));
    CHECK(width(f.bounds(first)) == 30);
    CHECK(f.bounds(second).bottom - f.bounds(second).top == 20);
    CHECK(width(f.bounds(second)) == 40);
}

TEST_CASE("an animation's progress rises over its duration after its delay, and holds at its end") {
    ElementFixture f;
    float before = -1;
    float during = -1;
    float after = -1;
    PrClockTime start{};
    UiAnimation animation{.duration = 1000, .ease = UiEase_Linear};
    uint32_t round = 0;
    f.build = [&] {
        if (round == 0)
            start = f.builder.time();
        animation.start = start;
        animation.delay = 500;
        float p = f.builder.progress(f.builder.div(f.root).size(10), animation);
        if (round == 0)
            before = p;
        else if (round == 1)
            during = p;
        else
            after = p;
        ++round;
    };
    f.frame(1000.0 / 60, 1);
    CHECK(before == 0);
    // An animation that waits out its delay asks for a frame at the time that it starts.
    CHECK(prUiOutput(f.ui).frameTime == start + 500);
    f.frame(1000, 1);
    CHECK(during > 0.4f);
    CHECK(during < 0.6f);
    f.frame(1000, 1);
    CHECK(after == 1);
    CHECK(!prUiOutput(f.ui).wantsFrame);
}

TEST_CASE("an element with a transition moves its values toward a new target over its duration") {
    ElementFixture f;
    PrLayoutNode node = kPrLayoutNodeNone;
    float target = 0;
    f.build = [&] { node = f.builder.div(f.root).size(10).opacity(target).transition().duration(1000); };
    f.frame();
    auto opacity = [&] {
        return prLayoutEffectStyleRecord(f.tree, f.record(node).groups[PrLayoutGroup_Effect]).opacity;
    };
    CHECK(opacity() == 0);
    target = 1;
    f.frame();
    f.frame(500);
    CHECK(opacity() > 0);
    CHECK(opacity() < 1);
    f.frame(1000);
    CHECK(opacity() == 1);
}

TEST_CASE("a transition moves an element's lengths in px, and a length that changes kind takes its value at once") {
    ElementFixture f;
    PrLayoutNode node = kPrLayoutNodeNone;
    UiLength target = 100;
    f.build = [&] { node = f.builder.div(f.root).h(10).w(target).transitionAll().duration(1000); };
    f.frame();
    CHECK(width(f.bounds(node)) == 100);
    target = 200;
    f.frame();
    f.frame(500);
    float midway = width(f.bounds(node));
    CHECK(midway > 100);
    CHECK(midway < 200);
    f.frame(1000);
    CHECK(width(f.bounds(node)) == 200);
    target = uiPct(50);
    f.frame();
    CHECK(width(f.bounds(node)) == 400);
}

TEST_CASE("a decorating line is in the element's color, its own or the one it inherits") {
    ElementFixture f;
    PrLayoutNode own = kPrLayoutNodeNone;
    PrLayoutNode inherits = kPrLayoutNodeNone;
    PrColor red = PrColor{1, 0, 0, 1};
    PrColor green = PrColor{0, 1, 0, 1};
    f.build = [&] {
        own = f.builder.span(f.root).underline().textColor(red).text("own");
        PrLayoutNode parent = f.builder.div(f.root).textColor(green);
        inherits = f.builder.span(parent).underline().text("inherited");
    };
    f.frame();
    CHECK(f.decoration(own).textDecorationColor == prColor16FromColor(red));
    CHECK(f.decoration(inherits).textDecorationColor == prColor16FromColor(green));
}

TEST_CASE("an element sized in characters measures none of its content, and fills a width that its container resolves") {
    ElementFixture f;
    PrLayoutNode sized = kPrLayoutNodeNone;
    PrLayoutNode filled = kPrLayoutNodeNone;
    f.build = [&] {
        sized = f.builder.div(f.builder.div(f.root).inlineFlex()).intrinsicChars(20).px(5).text("measured never");
        filled = f.builder.div(f.builder.div(f.root).w(300)).wFull().intrinsicChars(20);
    };
    f.frame();
    // Layout sizes the box as that many characters of its first font, and measures none of its content.
    CHECK(f.box(sized).containInline);
    CHECK(f.box(sized).intrinsicCharacters == 20);
    CHECK(width(f.bounds(filled)) == 300);
}

TEST_CASE("text ends in an ellipsis, takes a line height that is a multiple of its size, a decoration and a direction") {
    ElementFixture f;
    PrLayoutNode truncated = kPrLayoutNodeNone;
    PrLayoutNode underlined = kPrLayoutNodeNone;
    PrLayoutNode mirrored = kPrLayoutNodeNone;
    f.build = [&] {
        truncated = f.builder.div(f.root).w(40).truncate().leadingSnug().text("a long line of text");
        underlined = f.builder.span(f.root).underline().text("link");
        mirrored = f.builder.div(f.root).rtl().scaleX(-1).text("mirrored");
    };
    f.frame();
    PrLayoutBoxStyle box = f.box(truncated);
    CHECK(box.textOverflow == PrLayoutTextOverflow_Ellipsis);
    CHECK(box.overflowX == PrLayoutOverflow_Hidden);
    PrLayoutFontStyle font = prLayoutFontStyleRecord(f.tree, f.record(truncated).groups[PrLayoutGroup_Font]);
    CHECK(font.textWrapMode == PrLayoutTextWrapMode_Nowrap);
    CHECK(font.lineHeight.bits == prLayoutLineHeightNumber(1.375f).bits);
    CHECK(f.decoration(underlined).textDecorationLine == PrLayoutTextDecorationLine_Underline);
    PrLayoutFontStyle mirroredFont = prLayoutFontStyleRecord(f.tree, f.record(mirrored).groups[PrLayoutGroup_Font]);
    CHECK(mirroredFont.direction == PrTextDirection_Rtl);
    PrLayoutEffectStyle effect = prLayoutEffectStyleRecord(f.tree, f.record(mirrored).groups[PrLayoutGroup_Effect]);
    CHECK(effect.transform.matrix.m[0][0] == -1);
    CHECK(effect.transform.matrix.m[1][1] == 1);
}

TEST_CASE("a backdrop blurs and saturates what shows behind an element, and tabular digits ask the font for their feature") {
    UiFixture f;
    UiResources resources(nullptr);
    UiBuilder builder{{.ui = f.ui, .resources = &resources}};
    PrLayoutNode glass = kPrLayoutNodeNone;
    PrLayoutNode digits = kPrLayoutNodeNone;
    f.build = [&] {
        glass = builder.div(f.root).size(40).backdropBlur(20).backdropSaturate(1.5f);
        digits = builder.span(f.root).tabularNums().text("12:30");
    };
    f.frame();
    PrLayoutStyle record = prLayoutStyleRecord(f.tree, prLayoutNodeStyle(f.tree, glass));
    PrLayoutGroupIndex group = record.groups[PrLayoutGroup_Compositing];
    PrLayoutCompositingStyle compositing = prLayoutCompositingStyleRecord(f.tree, group);
    CHECK(compositing.backdrop != 0);
    PrLayoutStyle text = prLayoutStyleRecord(f.tree, prLayoutNodeStyle(f.tree, digits));
    CHECK(prLayoutFontStyleRecord(f.tree, text.groups[PrLayoutGroup_Font]).features != nullptr);
}

TEST_CASE("a grid of columns places its items in equal shares of its width, and a span covers several") {
    ElementFixture f;
    PrLayoutNode cells[3] = {};
    f.build = [&] {
        PrLayoutNode grid = f.builder.div(f.root).w(300).gridCols(3).gapX(0);
        cells[0] = f.builder.div(grid).h(10);
        cells[1] = f.builder.div(grid).h(10).colSpan(2);
        cells[2] = f.builder.div(grid).h(10);
    };
    f.frame();
    CHECK(width(f.bounds(cells[0])) == 100);
    CHECK(f.bounds(cells[1]).left == 100);
    CHECK(width(f.bounds(cells[1])) == 200);
    CHECK(f.bounds(cells[2]).top == 10);
}

TEST_CASE("a table cell spans the columns and the rows that its span gives it") {
    ElementFixture f;
    PrLayoutNode cells[4] = {};
    f.build = [&] {
        UiElement table = f.builder.div(f.root).table().tableFixed().borderCollapse().w(300);
        UiElement first = f.builder.div(table).tableRow();
        cells[0] = f.builder.div(first).tableCell().h(10);
        cells[1] = f.builder.div(first).tableCell().h(10);
        cells[2] = f.builder.div(first).tableCell().h(10).cellSpan(1, 2);
        UiElement second = f.builder.div(table).tableRow();
        cells[3] = f.builder.div(second).tableCell().h(10).cellSpan(2);
    };
    f.frame();
    CHECK(width(f.bounds(cells[0])) == 100);
    CHECK(f.bounds(cells[3]).left == 0);
    CHECK(width(f.bounds(cells[3])) == 200);
    CHECK(f.bounds(cells[2]).bottom - f.bounds(cells[2]).top == 20);
}

TEST_CASE("a grid of auto columns sizes each column by its widest item, as a table does") {
    ElementFixture f;
    PrLayoutNode cells[4] = {};
    f.build = [&] {
        PrLayoutNode grid = f.builder.div(f.root).w(300).gridCols(2, PrUiGridTrack_Auto).gapX(0).itemsStart();
        cells[0] = f.builder.div(grid).w(40).h(10);
        cells[1] = f.builder.div(grid).w(20).h(10);
        cells[2] = f.builder.div(grid).w(70).h(10);
        cells[3] = f.builder.div(grid).w(30).h(10);
    };
    f.frame();
    // The free room goes to the auto tracks equally: 300 - (70 + 30) = 200, each column 100 more.
    CHECK(f.bounds(cells[1]).left == f.bounds(cells[3]).left);
    CHECK(f.bounds(cells[1]).left > f.bounds(cells[2]).right - 1);
    CHECK(f.bounds(cells[2]).top == 10);
}

TEST_CASE("grid items that start at the same lines share a cell, whose track fits the widest of them") {
    ElementFixture f;
    PrLayoutNode grid = kPrLayoutNodeNone;
    PrLayoutNode cells[3] = {};
    f.build = [&] {
        UiElement row = f.builder.div(f.root).flexRow().itemsStart();
        grid = f.builder.div(row).grid().itemsStart();
        cells[0] = f.builder.div(grid).colStart(1).rowStart(1).w(40).h(10);
        cells[1] = f.builder.div(grid).colStart(1).rowStart(1).w(70).h(10);
        cells[2] = f.builder.div(grid).colStart(-1).rowStart(2).w(20).h(10);
    };
    f.frame();
    CHECK(f.bounds(cells[0]).left == f.bounds(cells[1]).left);
    CHECK(f.bounds(cells[0]).top == f.bounds(cells[1]).top);
    CHECK(width(f.bounds(grid)) == 70);
    CHECK(f.bounds(cells[2]).top == f.bounds(cells[0]).top + 10);
}

TEST_CASE("a grid item's line 0 is auto, so that it is placed in a free cell, and a span covers one track at least") {
    ElementFixture f;
    PrLayoutNode cells[3] = {};
    f.build = [&] {
        UiElement grid = f.builder.div(f.root).w(90).grid().gridCols(3);
        cells[0] = f.builder.div(grid).h(10).colStart(2).colSpan(0);
        cells[1] = f.builder.div(grid).h(10).colStart(2).rowStart(1).colAuto();
        cells[2] = f.builder.div(grid).h(10).colSpanFull().rowAuto();
    };
    f.frame();
    CHECK(f.bounds(cells[0]).left == 30);
    CHECK(width(f.bounds(cells[0])) == 30);
    // An item locked to its row is placed before those whose row is auto, so the first column is free.
    CHECK(f.bounds(cells[1]).left == 0);
    CHECK(f.bounds(cells[1]).top == 0);
    CHECK(width(f.bounds(cells[2])) == 90);
    CHECK(f.bounds(cells[2]).top == 10);
}

TEST_CASE("a transition moves each channel of a text color evenly, and a color from transparent keeps its hue") {
    ElementFixture f;
    bool on = false;
    PrLayoutNode text = kPrLayoutNodeNone;
    PrLayoutNode fill = kPrLayoutNodeNone;
    f.build = [&] {
        UiElement a = f.builder.div(f.root).size(10).transition().duration(200);
        a.textColor(on ? PrColor{1, 1, 1, 1} : PrColor{0.6f, 0.2f, 0.4f, 1});
        text = a;
        UiElement b = f.builder.div(f.root).size(10).transition().duration(200);
        b.bg(on ? PrColor{1, 1, 1, 1} : PrColor{0, 0, 0, 0});
        fill = b;
    };
    f.frame();
    f.frame(500);
    on = true;
    f.frame(0);
    PrColor last = prColorFromColor16(f.color(text).color);
    PrColor mid{};
    for (uint32_t i = 0; i < 4; ++i) {
        f.frame(40);
        if (i == 0)
            mid = prColorFromColor16(f.decoration(fill).background);
        PrColor c = prColorFromColor16(f.color(text).color);
        // Every channel rises toward white, and the channels keep their order until they meet.
        CHECK(c.r >= last.r);
        CHECK(c.g >= last.g);
        CHECK(c.b >= last.b);
        CHECK(c.r >= c.b);
        CHECK(c.b >= c.g);
        last = c;
    }
    // Partway in, the white that fades in is white at partial alpha, not gray.
    CHECK(mid.a > 0.05f);
    CHECK(mid.a < 0.95f);
    CHECK(mid.r == doctest::Approx(1).epsilon(0.01));
}

TEST_CASE("an element that holds the press stays hovered while a drag takes the pointer outside it") {
    ElementFixture f;
    bool hovered = false;
    f.build = [&] {
        UiElement handle = f.builder.div(f.root).size(40).pressable();
        hovered = handle.hovered();
        f.builder.div(f.root).size(40);
    };
    f.frame();
    f.move(20, 20);
    f.frame();
    CHECK(hovered);
    f.move(20, 60);
    f.frame();
    CHECK_FALSE(hovered);
    f.move(20, 20);
    f.down(20, 20);
    f.frame();
    f.move(300, 300);
    f.frame();
    CHECK(hovered);
    f.up(300, 300);
    f.frame();
    CHECK_FALSE(hovered);
}

TEST_CASE("a style that gains a transition with a new value moves from the value before it, as CSS's does") {
    ElementFixture f;
    bool changed = false;
    PrLayoutNode node = kPrLayoutNodeNone;
    f.build = [&] {
        UiElement e = f.builder.div(f.root).h(10);
        if (changed)
            e.w(200).transitionAll().duration(200);
        else
            e.w(100);
        node = e;
        // The record cache keeps the styles of elements that close before the frame's end.
        f.builder.div(f.root).h(10);
    };
    f.frame();
    f.frame(500);
    changed = true;
    f.frame(0);
    f.frame(100);
    float mid = prLayoutUnitToPx(prLayoutWordPxValue(f.box(node).width.bits));
    CHECK(mid > 100);
    CHECK(mid < 200);
    f.frame(500);
    CHECK(prLayoutUnitToPx(prLayoutWordPxValue(f.box(node).width.bits)) == doctest::Approx(200));
}

TEST_CASE("a deferred call runs as the build returns, once for each time that the build defers it") {
    UiFixture f;
    int runs = 0;
    auto count = [](void* context, PrUi*) { ++*static_cast<int*>(context); };
    f.build = [&] {
        prUiDefer(f.ui, count, &runs);
        prUiDefer(f.ui, count, &runs);
        CHECK(runs == 0);
    };
    f.frame(1000.0 / 60, 1);
    CHECK(runs == 2);
}

TEST_CASE("a deferred call restyles an element that the build created, before the builder's end, as an owner does") {
    ElementFixture f;
    struct Owner {
        PrUiBuilder* builder;
        PrLayoutNode last;
        int runs;
    } owner{f.builder.handle(), kPrLayoutNodeNone, 0};
    PrLayoutNode first = kPrLayoutNodeNone;
    f.build = [&] {
        UiElement row = f.builder.div(f.root).flex();
        first = f.builder.div(row).w(10).h(10).node();
        owner.last = f.builder.div(row).w(10).h(10).node();
        // Only once the build returns is the last child known, which the deferred call widens.
        prUiDefer(f.ui, [](void* context, PrUi*) {
            Owner* o = static_cast<Owner*>(context);
            ++o->runs;
            prUiBuilderOpen(o->builder, o->last);
            prUiBuilderWidth(o->builder, prLayoutLengthPx(30));
        }, &owner);
    };
    f.frame();
    CHECK(owner.runs == 1);
    CHECK(prLayoutUnitToPx(prLayoutWordPxValue(f.box(first).width.bits)) == 10);
    CHECK(prLayoutUnitToPx(prLayoutWordPxValue(f.box(owner.last).width.bits)) == 30);
    // The next round's build defers it again.
    f.frame();
    CHECK(owner.runs == 2);
    CHECK(prLayoutUnitToPx(prLayoutWordPxValue(f.box(owner.last).width.bits)) == 30);
}

TEST_CASE("a memo whose inputs are unchanged is kept unbuilt, and one whose inputs change is built again") {
    ElementFixture f;
    Builds builds;
    uint32_t last = 2;
    PrLayoutNode panel = kPrLayoutNodeNone;
    f.build = [&] { panel = f.builder.memo(f.root, TestPanel{.builds = &builds, .last = last}); };
    f.frame();
    CHECK(builds.panels == 1);
    CHECK(builds.rows == 3);
    CHECK(f.bounds(panel).right == 400);
    f.frame();
    f.frame();
    CHECK(builds.panels == 1);
    CHECK(builds.rows == 3);
    CHECK(prLayoutTreeStats(f.tree).frameNodesKept != 0);
    CHECK(f.bounds(panel).right == 400);

    // The panel's inputs change, so it builds again, and of its rows only the one whose inputs changed.
    last = 50;
    f.frame();
    CHECK(builds.panels == 2);
    CHECK(builds.rows == 4);
}

TEST_CASE("input that reaches a memo inside a kept one builds it alone, and its result builds the build around it") {
    ElementFixture f;
    Builds builds;
    uint32_t clicks = 0;
    f.build = [&] {
        UiElement panel = f.builder.div(f.root).flexCol();
        for (uint32_t i = 0; i < 2; ++i) {
            if (f.builder.memo(panel, TestRow{.builds = &builds, .value = i}).clicked)
                ++clicks;
        }
    };
    f.frame();
    CHECK(builds.rows == 2);
    f.frame();
    CHECK(builds.rows == 2);

    // Hovering the first row builds it again, wider, and keeps the second.
    f.move(10, 5);
    f.frame();
    CHECK(builds.rows == 3);
    f.frame();
    CHECK(builds.rows == 3);

    // A click on it reports the click to the build around it.
    f.press(10, 5);
    f.frame();
    CHECK(clicks == 1);
}

TEST_CASE("a memo keeps the popup that a node of it owns, and a memo in the popup is built alone as the pointer reaches it") {
    ElementFixture f;
    Builds builds;
    PrLayoutNode menu = kPrLayoutNodeNone;
    f.build = [&] { f.builder.memo(f.root, TestMenu{.builds = &builds, .menu = &menu}); };
    f.frame();
    f.frame();
    f.frame();
    CHECK(builds.panels == 1);
    CHECK(builds.rows == 2);
    CHECK(f.bounds(menu).top == 30);
    CHECK(f.bounds(menu).left == 0);

    // The pointer reaches the first cell, which builds again in its place in the popup, and the panel stays kept.
    f.move(10, 35);
    f.frame();
    CHECK(builds.panels == 1);
    CHECK(builds.rows == 3);
    PrLayoutNode first = prLayoutNodeFirstChild(f.tree, menu);
    CHECK(width(f.bounds(first)) == 200);
    CHECK(f.bounds(menu).top == 30);
}

TEST_CASE("a row inside a kept panel is built alone from the inputs that it kept when the pointer reaches it") {
    ElementFixture f;
    Builds builds;
    PrLayoutNode panel = kPrLayoutNodeNone;
    f.build = [&] { panel = f.builder.memo(f.root, TestPanel{.builds = &builds, .last = 2}); };
    f.frame();
    f.frame();
    CHECK(builds.panels == 1);
    CHECK(builds.rows == 3);
    f.move(10, 25);
    f.frame();
    // The panel reads no row's result, so it stays kept while the hovered row is built again in its place.
    CHECK(builds.panels == 1);
    CHECK(builds.rows == 4);
    PrLayoutNode second = prLayoutNodeNextSibling(f.tree, prLayoutNodeFirstChild(f.tree, panel));
    CHECK(width(f.bounds(second)) == 200);
}

TEST_CASE("a memo that read an extent is built again when the layout gives the extent another value") {
    ElementFixture f;
    Builds builds;
    float width = 400;
    PrLayoutNode meter = kPrLayoutNodeNone;
    f.build = [&] {
        UiElement box = f.builder.div(f.root).w(width);
        meter = f.builder.memo(box, TestMeter{.builds = &builds});
    };
    f.frame();
    CHECK(childCount(f.tree, meter) == 4);
    uint32_t settled = builds.meters;
    f.frame();
    CHECK(builds.meters == settled);
    width = 250;
    f.frame();
    CHECK(builds.meters > settled);
    CHECK(childCount(f.tree, meter) == 2);
}

TEST_CASE("a memo kept under a parent whose text changed is built again, and inherits the new text") {
    ElementFixture f;
    Builds builds;
    PrColor color{1, 0, 0, 1};
    PrLayoutNode row = kPrLayoutNodeNone;
    f.build = [&] {
        UiElement box = f.builder.div(f.root).textColor(color);
        row = f.builder.memo(box, TestRow{.builds = &builds, .value = 1});
    };
    f.frame();
    f.frame();
    CHECK(builds.rows == 1);
    color = PrColor{0, 1, 0, 1};
    f.frame();
    CHECK(builds.rows == 2);
    CHECK(sameColor(f.color(row).color, color));
}

TEST_CASE("a kept memo's root takes the caller's style after memo returns, as a built one does") {
    ElementFixture f;
    Builds builds;
    PrLayoutNode row = kPrLayoutNodeNone;
    f.build = [&] { row = f.builder.memo(f.root, TestRow{.builds = &builds, .value = 1}).root.ml(30); };
    f.frame();
    CHECK(f.bounds(row).left == 30);
    f.frame();
    f.frame();
    CHECK(builds.rows == 1);
    CHECK(f.bounds(row).left == 30);
    CHECK(width(f.bounds(row)) == 100);
}

TEST_CASE("a memo may be a struct local to the function that memoizes part of its build with it") {
    ElementFixture f;
    uint32_t builds = 0;
    uint32_t wide = 40;
    PrLayoutNode node = kPrLayoutNodeNone;
    f.build = [&] {
        // The memo's build sees nothing of the function but its inputs.
        struct Memo {
            uint32_t* builds;
            uint32_t wide;
            bool operator==(const Memo&) const = default;

            void build(UiBuilder& ui, UiElement root) const {
                ++*builds;
                root.flexRow().h(10);
                ui.div(root).w(float(wide)).h(10);
            }
        };
        node = f.builder.memo(f.root, Memo{.builds = &builds, .wide = wide});
    };
    f.frame();
    f.frame();
    CHECK(builds == 1);
    wide = 60;
    f.frame();
    CHECK(builds == 2);
    CHECK(width(f.bounds(prLayoutNodeFirstChild(f.tree, node))) == 60);
}

TEST_CASE("a memo whose element moves to a new value is kept in each frame of the move, which still moves it") {
    ElementFixture f;
    float target = 0;
    uint32_t builds = 0;
    PrLayoutNode node = kPrLayoutNodeNone;
    f.build = [&] {
        struct Memo {
            float target;
            uint32_t* builds;
            bool operator==(const Memo&) const = default;

            void build(UiBuilder& ui, UiElement root) const {
                ++*builds;
                ui.div(root).size(10).opacity(target).transition().duration(1000);
            }
        };
        node = f.builder.memo(f.root, Memo{.target = target, .builds = &builds});
    };
    f.frame();
    target = 1;
    f.frame();
    CHECK(builds == 2);
    PrLayoutNode div = prLayoutNodeFirstChild(f.tree, node);
    auto opacity = [&] { return prLayoutEffectStyleRecord(f.tree, f.record(div).groups[PrLayoutGroup_Effect]).opacity; };
    f.frame(250);
    float quarter = opacity();
    f.frame(250);
    float half = opacity();
    CHECK(quarter > 0);
    CHECK(half > quarter);
    CHECK(half < 1);
    CHECK(prUiOutput(f.ui).wantsFrame);
    f.frame(1000);
    CHECK(opacity() == 1);
    CHECK(builds == 2);
    // At rest, it asks for no more frames.
    f.frame(100);
    CHECK(!prUiOutput(f.ui).wantsFrame);
}

TEST_CASE("an element in a kept memo follows the text color that moves on the element above it") {
    ElementFixture f;
    bool hot = false;
    uint32_t builds = 0;
    PrLayoutNode root = kPrLayoutNodeNone;
    f.build = [&] {
        struct Memo {
            bool hot;
            uint32_t* builds;
            bool operator==(const Memo&) const = default;

            void build(UiBuilder& ui, UiElement root) const {
                ++*builds;
                UiElement panel = ui.div(root).textColor(hot ? PrColor{1, 0, 0, 1} : PrColor{0, 0, 1, 1})
                    .transitionColors().duration(1000);
                ui.span(panel).text("label");
            }
        };
        root = f.builder.memo(f.root, Memo{.hot = hot, .builds = &builds});
    };
    f.frame();
    hot = true;
    f.frame();
    PrLayoutNode label = prLayoutNodeFirstChild(f.tree, prLayoutNodeFirstChild(f.tree, root));
    auto red = [&] {
        PrLayoutGroupIndex color = f.record(label).groups[PrLayoutGroup_Color];
        return float(prLayoutColorStyleRecord(f.tree, color).color.r);
    };
    f.frame(500);
    float half = red();
    CHECK(half > 0);
    CHECK(half < 1);
    f.frame(1000);
    CHECK(red() == 1);
    CHECK(builds == 2);
}

TEST_CASE("a memo of elements with transitions that do not move is kept in the next frame, within their duration") {
    ElementFixture f;
    uint32_t builds = 0;
    f.build = [&] {
        struct Memo {
            uint32_t* builds;
            bool operator==(const Memo&) const = default;

            void build(UiBuilder& ui, UiElement root) const {
                ++*builds;
                ui.div(root).size(10).opacity(0.5f).transition().duration(1000);
            }
        };
        f.builder.memo(f.root, Memo{.builds = &builds});
    };
    f.frame();
    f.frame(100);
    CHECK(builds == 1);
}

TEST_CASE("a round's misses name the memo that it built again and the condition that failed") {
    ElementFixture f;
    struct Misses {
        PrUiKeepMiss last;
        uint32_t count;
    } misses{};
    prUiSetKeepMissFn(f.ui, [](void* context, PrUi*, const PrUiKeepMiss* miss) {
        Misses& m = *static_cast<Misses*>(context);
        m.last = *miss;
        ++m.count;
    }, &misses);
    uint32_t wide = 40;
    float opacity = 0;
    PrLayoutNode node = kPrLayoutNodeNone;
    f.build = [&] {
        struct Memo {
            uint32_t wide;
            float opacity;
            bool operator==(const Memo&) const = default;

            void build(UiBuilder& ui, UiElement root) const {
                ui.div(root).w(float(wide)).h(10).opacity(opacity).transition().duration(1000);
            }
        };
        node = f.builder.memo(f.root, Memo{.wide = wide, .opacity = opacity});
    };
    f.frame();
    CHECK(misses.last.kind == PrUiKeepMissKind_Unbuilt);
    CHECK(misses.last.node == node);
    misses.count = 0;
    f.frame();
    CHECK(misses.count == 0);
    wide = 60;
    f.frame();
    CHECK(misses.count == 1);
    CHECK(misses.last.kind == PrUiKeepMissKind_Inputs);
    CHECK(prUiKeepMissName(misses.last.kind) == "Inputs");
    // The opacity moves over a second, which the builder moves in each frame without building the memo again.
    opacity = 1;
    f.frame();
    CHECK(misses.count == 2);
    f.frame(500);
    CHECK(misses.count == 2);
    prUiSetKeepMissFn(f.ui, nullptr, nullptr);
}

TEST_CASE("resources keep copies of their families' names in place as styles name more families") {
    UiFixture f;
    char sans[] = "Short Sans";
    char serif[] = "Short Serif";
    char mono[] = "A monospaced family with a name past the inline capacity";
    PrUiResourcesDesc desc = prUiResourcesDescDefault(nullptr);
    desc.sans = prFontFamilyFromName(sans);
    desc.serif = prFontFamilyFromName(serif);
    desc.mono = prFontFamilyFromName(mono);
    PrUiResources* resources = prUiResourcesCreate(&desc);
    sans[0] = serif[0] = mono[0] = '?';
    PrFontFamily families[] = {
        prUiResourcesSans(resources), prUiResourcesSerif(resources), prUiResourcesMono(resources),
    };
    auto check = [&] {
        CHECK(families[0].name == "Short Sans");
        CHECK(families[1].name == "Short Serif");
        CHECK(families[2].name == "A monospaced family with a name past the inline capacity");
    };
    check();

    PrUiBuilderDesc builderDesc = prUiBuilderDescDefault(f.ui);
    builderDesc.resources = resources;
    PrUiBuilder* builder = prUiBuilderCreate(&builderDesc);
    char name[] = "Family A";
    PrUiOp first = prUiBuilderFontFamilyOp(builder, prFontFamilyFromName(name));
    for (char c = 'B'; c <= 'Z'; ++c) {
        name[7] = c;
        prUiBuilderFontFamilyOp(builder, prFontFamilyFromName(name));
    }
    check();
    // A family that a style named before is found by its name, and does not join again.
    CHECK(prUiBuilderFontFamilyOp(builder, prFontFamilyFromName("Family A")).a == first.a);
    CHECK(prUiBuilderFontFamilyOp(builder, families[1]).a == 1);
    prUiBuilderDestroy(builder);
    prUiResourcesDestroy(resources);
}

TEST_CASE("a path element draws its parts, each parsed once by the resources, scaled from the view box to the styled size") {
    UiFixture f;
    UiResources resources(nullptr);
    UiBuilder builder{{.ui = f.ui, .resources = &resources}};
    PrLayoutNode icon = kPrLayoutNodeNone;
    const PrPath* path = resources.path("M2 2L22 22");
    CHECK(resources.path("M2 2L22 22") == path);
    // A stroke, and a fill above it.
    const UiPathPart parts[] = {{"M2 2L22 22", 2}, {"M10 2H14V6Z"}};
    f.build = [&] {
        UiPath drawn{.parts = parts, .viewBox = PrVec2{24, 24}, .color = PrColor{1, 0, 0, 1}};
        icon = builder.path(f.root, drawn).size(14);
    };
    f.frame();
    PrLayoutContent content = prLayoutNodeContent(f.tree, icon);
    REQUIRE(content.kind == PrLayoutContentKind_Path);
    REQUIRE(content.path.partCount == 2);
    CHECK(prPathId(content.path.parts[0].path) == prPathId(path));
    CHECK(content.path.parts[0].strokeWidth == 2);
    CHECK(prPathId(content.path.parts[1].path) == prPathId(resources.path("M10 2H14V6Z")));
    CHECK(content.path.parts[1].strokeWidth == 0);
    PrRect bounds = prLayoutRectToPx(prLayoutNodeBounds(f.tree, icon, PrLayoutCoordinates_Viewport));
    CHECK(width(bounds) == 14);
}

TEST_CASE("a path element whose data changes in every frame keeps the cache of paths bounded, and frees no path in use") {
    UiFixture f;
    PrPathCache* cache = prPathCacheCreate();
    PrUiResourcesDesc desc = prUiResourcesDescDefault(nullptr);
    desc.paths = cache;
    PrUiResources* resources = prUiResourcesCreate(&desc);
    PrUiBuilderDesc builderDesc = prUiBuilderDescDefault(f.ui);
    builderDesc.resources = resources;
    PrUiBuilder* made = prUiBuilderCreate(&builderDesc);
    UiBuilder builder(made);
    // An icon built in every round, an icon in a memo that later rounds keep unbuilt, and a wire whose data changes.
    struct Memo {
        uint32_t* builds;
        bool operator==(const Memo&) const = default;

        void build(UiBuilder& ui, UiElement root) const {
            ++*builds;
            const UiPathPart part{.data = "M0 0H10V10Z"};
            ui.path(root, UiPath{.parts = Span<const UiPathPart>(&part, 1), .viewBox = PrVec2{10, 10}}).size(10);
        }
    };
    uint32_t builds = 0;
    PrLayoutNode icon = kPrLayoutNodeNone;
    PrLayoutNode memo = kPrLayoutNodeNone;
    PrLayoutNode wire = kPrLayoutNodeNone;
    bool wired = true;
    String data;
    uint32_t step = 0;
    f.build = [&] {
        const UiPathPart iconPart{.data = "M2 2L22 22", .strokeWidth = 2};
        icon = builder.path(f.root, UiPath{.parts = Span<const UiPathPart>(&iconPart, 1), .viewBox = PrVec2{24, 24}}) .size(24);
        memo = builder.memo(f.root, Memo{.builds = &builds});
        if (!wired)
            return;
        char digits[kPrU64TextMaxBytes];
        data.assign("M0 5L").append(PrStringView{digits, prU64Format(40 + step, digits, 10)}).append(" 5");
        const UiPathPart wirePart{.data = data, .strokeWidth = 2};
        wire = builder.path(f.root, UiPath{.parts = Span<const UiPathPart>(&wirePart, 1), .viewBox = PrVec2{80, 10}})
            .w(80).h(10);
    };
    f.frame();
    auto idOf = [&](PrLayoutNode node) { return prPathId(prLayoutNodeContent(f.tree, node).path.parts[0].path); };
    uint64_t iconId = idOf(icon);
    uint64_t memoId = idOf(prLayoutNodeFirstChild(f.tree, memo));
    uint32_t bound = prPathCacheCount(cache);
    CHECK(bound == 3);
    for (step = 1; step <= 500; ++step) {
        f.frame();
        // Each frame's wire is a new path, and the cache keeps no more than the frame's content holds.
        CHECK(prPathCacheCount(cache) <= bound);
        const PrPath* drawn = prLayoutNodeContent(f.tree, wire).path.parts[0].path;
        CHECK(prPathPoints(drawn)[1].x == float(40 + step));
    }
    CHECK(builds == 1);
    // The icons' paths were parsed once, and a find gives them still.
    CHECK(idOf(icon) == iconId);
    CHECK(idOf(prLayoutNodeFirstChild(f.tree, memo)) == memoId);
    CHECK(prPathId(prUiResourcesPath(resources, "M2 2L22 22")) == iconId);
    CHECK(prPathId(prUiResourcesPath(resources, "M0 0H10V10Z")) == memoId);
    // The frame that leaves the wire out removes its node as it ends, after the round's collection, and the next
    // frame's collection frees its path.
    wired = false;
    f.frame();
    f.frame();
    CHECK(prPathCacheCount(cache) == 2);
    prUiBuilderDestroy(made);
    prUiResourcesDestroy(resources);
    prPathCacheDestroy(cache);
}

TEST_CASE("a drawing element draws what it records over the box that its style gives it") {
    ElementFixture f;
    PrLayoutNode canvas = kPrLayoutNodeNone;
    f.build = [&] {
        canvas = f.builder.drawing(f.root, 0, [](PrDrawRecorder* recorder) {
            prDrawShape(recorder, prDrawGeometryRect(PrRect{0, 0, 10, 10}), {.color = PrColor{1, 0, 0, 1}});
        }).w(120).h(40);
    };
    f.frame();
    PrLayoutContent content = prLayoutNodeContent(f.tree, canvas);
    REQUIRE(content.kind == PrLayoutContentKind_Picture);
    PrRect covered = prDrawPictureFacts(content.picture).bounds;
    CHECK(covered.left <= 0);
    CHECK(covered.right >= 10);
    PrRect bounds = f.bounds(canvas);
    CHECK(width(bounds) == 120);
    CHECK(bounds.bottom - bounds.top == 40);
}

TEST_CASE("a drawing records only at a new revision, and keeps the picture that it holds at the same one") {
    ElementFixture f;
    uint64_t revision = 1;
    uint32_t records = 0;
    PrLayoutNode canvas = kPrLayoutNodeNone;
    f.build = [&] {
        canvas = f.builder.drawing(f.root, revision, [&](PrDrawRecorder* recorder) {
            ++records;
            prDrawShape(recorder, prDrawGeometryRect(PrRect{0, 0, 10, 10}), {.color = PrColor{1, 0, 0, 1}});
        }).w(120).h(40);
    };
    f.frame();
    const PrDrawPicture* first = prLayoutNodeContent(f.tree, canvas).picture;
    f.frame();
    CHECK(records == 1);
    CHECK(prLayoutNodeContent(f.tree, canvas).picture == first);
    revision = 2;
    f.frame();
    CHECK(records == 2);
    CHECK(prLayoutNodeContent(f.tree, canvas).picture != first);
    CHECK(prLayoutNodeContent(f.tree, canvas).revision == 2);
    // A drawing at revision 0 records in every round.
    revision = 0;
    f.frame();
    f.frame();
    CHECK(records == 4);
}

TEST_CASE("the visible rows of a list hold the rows that its scroll container shows, and pads for the rest") {
    ElementFixture f;
    constexpr uint32_t kCount = 1000;
    constexpr float kRow = 20;
    UiRows shown{.content = UiElement(&f.builder, kPrLayoutNodeNone)};
    PrLayoutNode scroll = kPrLayoutNodeNone;
    PrLayoutNode firstRow = kPrLayoutNodeNone;
    f.build = [&] {
        UiElement list = f.builder.div(f.root).h(200).w(100).overflowYAuto();
        scroll = list;
        shown = f.builder.visibleRows(list, kCount, kRow);
        for (uint32_t i = 0; i < shown.count; ++i) {
            PrLayoutNode row = f.builder.div(shown.content, PrUiKey(shown.first + i + 1)).h(kRow);
            if (i == 0)
                firstRow = row;
        }
    };
    f.frame();
    // Ten rows show, and the window adds a few below them, and once scrolled, a few above them too.
    CHECK(shown.first == 0);
    CHECK(shown.count == 15);
    CHECK(f.bounds(shown.content).bottom - f.bounds(shown.content).top == kRow * kCount);
    prLayoutNodeSetScroll(f.tree, scroll, prLayoutScrollVecFromPx(PrDVec2{0, double(kRow * 500 + 5)}));
    f.frame();
    CHECK(shown.first == 496);
    CHECK(shown.count == 19);
    CHECK(f.bounds(firstRow).top == kRow * 496 - (kRow * 500 + 5));
    // Past the end, the window holds the last rows.
    prLayoutNodeSetScroll(f.tree, scroll, prLayoutScrollVecFromPx(PrDVec2{0, double(kRow * kCount)}));
    f.frame();
    CHECK(shown.first + shown.count == kCount);
}

TEST_CASE("an image element draws its picture at its natural size, or fitted and placed as its style says") {
    ElementFixture f;
    uint8_t texels[8 * 4 * 4] = {};
    const PrTextureSource* picture =
        prTextureSourceCreateCopy(PrPixelView{texels, 8 * 4, {8, 4}}, PrPixelFormat_Rgba8, PrTextureAlpha_None);
    PrLayoutNode natural = kPrLayoutNodeNone;
    PrLayoutNode fitted = kPrLayoutNodeNone;
    f.build = [&] {
        PrLayoutNode column = f.builder.div(f.root).flexCol().itemsStart();
        natural = f.builder.image(column, {.source = picture});
        fitted = f.builder.image(column, {.source = picture, .rendering = PrLayoutImageRendering_Pixelated})
            .size(40).objectContain().objectLeft();
    };
    f.frame();
    PrLayoutContent content = prLayoutNodeContent(f.tree, natural);
    REQUIRE(content.kind == PrLayoutContentKind_Image);
    CHECK(content.image == picture);
    CHECK(content.upright);
    CHECK(width(f.bounds(natural)) == 8);
    CHECK(prLayoutNodeContent(f.tree, fitted).rendering == PrLayoutImageRendering_Pixelated);
    CHECK(width(f.bounds(fitted)) == 40);
    PrLayoutDecorationStyle decoration = f.decoration(fitted);
    CHECK(decoration.objectFit == PrLayoutObjectFit_Contain);
    CHECK(decoration.objectPositionX.bits == prLayoutLengthPercent(0).bits);
    CHECK(decoration.objectPositionY.bits == prLayoutLengthPercent(50).bits);
    prTextureSourceRelease(picture);
}

TEST_CASE("a call that makes a flex or grid container keeps the outside of the element's display") {
    ElementFixture f;
    PrLayoutNode inlineGrid = kPrLayoutNodeNone;
    PrLayoutNode inlineFlex = kPrLayoutNodeNone;
    PrLayoutNode blockGrid = kPrLayoutNodeNone;
    PrLayoutNode none = kPrLayoutNodeNone;
    PrLayoutNode reset = kPrLayoutNodeNone;
    f.build = [&] {
        inlineGrid = f.builder.div(f.root).inlineGrid().gridCols(2);
        inlineFlex = f.builder.span(f.root).flexCol();
        blockGrid = f.builder.div(f.root).gridRows(2);
        none = f.builder.div(f.root).hidden().flexRow();
        reset = f.builder.div(f.root).inlineGrid().gridCols(2).flex();
    };
    f.frame();
    CHECK(f.box(inlineGrid).display == PrLayoutDisplay_InlineGrid);
    CHECK(f.box(inlineFlex).display == PrLayoutDisplay_InlineFlex);
    CHECK(f.box(blockGrid).display == PrLayoutDisplay_Grid);
    CHECK(f.box(none).display == PrLayoutDisplay_None);
    CHECK(f.box(reset).display == PrLayoutDisplay_Flex);
}

TEST_CASE("a replaced element clips what it draws at its content box, unless its style sets another overflow") {
    ElementFixture f;
    PrLayoutNode clipped = kPrLayoutNodeNone;
    PrLayoutNode shown = kPrLayoutNodeNone;
    PrLayoutNode block = kPrLayoutNodeNone;
    f.build = [&] {
        clipped = f.builder.replaced(f.root).size(40).objectCover();
        shown = f.builder.replaced(f.root).size(40).overflowVisible();
        block = f.builder.div(f.root).size(40);
    };
    f.frame();
    PrLayoutBoxStyle box = f.box(clipped);
    CHECK(box.overflowX == PrLayoutOverflow_Clip);
    CHECK(box.overflowY == PrLayoutOverflow_Clip);
    for (PrLayoutVisualBox side : box.clipBox)
        CHECK(side == PrLayoutVisualBox_ContentBox);
    CHECK(f.box(shown).overflowX == PrLayoutOverflow_Visible);
    CHECK(f.box(block).overflowX == PrLayoutOverflow_Visible);
}

TEST_CASE("a text-editing element takes focus, takes the typed text, and reports the new text") {
    ElementFixture f;
    String value;
    PrLayoutNode field = kPrLayoutNodeNone;
    bool focus = false;
    f.build = [&] {
        UiElement input = f.builder.div(f.root).w(200).h(30);
        if (focus)
            input.takeFocus();
        field = input;
        PrStringView changed{};
        if (input.edit({.value = value}, &changed))
            value = changed;
    };
    f.frame();
    focus = true;
    f.frame();
    focus = false;
    CHECK(prUiIsFocused(f.ui, field));
    f.text("c");
    f.frame();
    CHECK(value == "c");
    f.text("at");
    f.frame();
    CHECK(value == "cat");
    // The pointer over the input shows the text cursor.
    f.move(20, 10);
    f.frame();
    CHECK(prUiOutput(f.ui).cursor == PrAppCursor_Text);
}

TEST_CASE("a focused text input keeps the keys that type text, and an ancestor takes the other keys and the keys it "
        "captures") {
    ElementFixture f;
    String value;
    bool focus = false;
    Array<String> seen;
    f.build = [&] {
        UiElement page(&f.builder, f.root);
        if (page.keyPressed('I'))
            seen.push("I");
        if (page.keyPressed('I', PrAppModifierFlag_Control))
            seen.push("Ctrl I");
        if (page.keyCaptured(PrAppKey_Escape))
            seen.push("Escape");
        UiElement input = f.builder.div(page).w(200).h(30);
        if (focus)
            input.takeFocus();
        PrStringView changed{};
        if (input.edit({.value = value}, &changed))
            value = changed;
    };
    f.frame();
    // With nothing focused, the page's claim takes the bare letter.
    f.key('I');
    f.frame();
    CHECK(seen == Array<String>({"I"}));
    focus = true;
    f.frame();
    focus = false;
    seen.clear();
    // Keys that come as soon as the input takes focus wait for the claims of the input. The input takes the letter. The
    // page takes the chord and the key that it captures.
    f.key('I');
    f.key('I', PrAppModifierFlag_Shift);
    f.key('I', PrAppModifierFlag_Control);
    f.key(PrAppKey_Escape);
    f.frame(1000.0 / 60, 16);
    CHECK(seen == Array<String>({"Ctrl I", "Escape"}));
}

TEST_CASE("a tooltip shows below its anchor once the pointer rests on the anchor, takes no focus, and lets presses "
        "through") {
    ElementFixture f;
    PrLayoutNode tip = kPrLayoutNodeNone;
    PrLayoutNode under = kPrLayoutNodeNone;
    f.build = [&] {
        under = f.builder.div(f.root).absolute().left(0).top(30).w(200).h(40).pressFocus();
        UiElement button = f.builder.div(f.root).absolute().left(40).top(10).w(40).h(20).pressFocus();
        tip = kPrLayoutNodeNone;
        if (button.hoveredFor(500))
            tip = f.builder.tooltip(button, 3).w(60).h(16);
    };
    f.frame();
    f.move(50, 15);
    f.frame(100);
    CHECK(tip == kPrLayoutNodeNone);
    // The wait asks for the frame that ends it.
    CHECK(prUiOutput(f.ui).frameTime - f.now() == doctest::Approx(500));
    // The frame that creates the tooltip places it by the extent that its layout gives it.
    f.frame(500);
    REQUIRE(tip != kPrLayoutNodeNone);
    CHECK(prClockTimeIsNone(prUiOutput(f.ui).frameTime));
    PrRect placed = f.bounds(tip);
    CHECK(placed.left == 30);
    CHECK(placed.top == 36);
    CHECK_FALSE(prUiIsFocusWithin(f.ui, tip));
    // A press where the tooltip floats reaches what is under it.
    f.press(50, 40);
    f.frame();
    CHECK(prUiIsFocusWithin(f.ui, under));
}

TEST_CASE("a popup with no anchor element is dismissed by a press anywhere outside the popup") {
    ElementFixture f;
    bool open = true;
    f.build = [&] {
        UiElement area = f.builder.div(f.root).w(400).h(400);
        if (!open)
            return;
        PrAppPopupPlacement placement{.anchor = PrRect{20, 30, 20, 30}, .side = PrAppPopupSide_Below};
        UiElement menu = f.builder.popup({.from = area, .key = 7, .placement = placement});
        menu.w(120).h(60);
        if (menu.dismissed(kPrLayoutNodeNone))
            open = false;
    };
    f.frame();
    f.frame();
    // A press within the popup keeps it open. A press on the area that it floats over closes it.
    f.press(40, 50);
    f.frame();
    CHECK(open);
    f.press(300, 300);
    f.frame();
    CHECK_FALSE(open);
}

TEST_CASE("a press in a popup opened from inside another popup does not dismiss the outer one") {
    ElementFixture f;
    bool menuOpen = true;
    bool subOpen = true;
    f.build = [&] {
        UiElement trigger = f.builder.div(f.root).w(60).h(20);
        if (!menuOpen)
            return;
        PrAppPopupPlacement below{.anchor = PrRect{0, 0, 60, 20}, .side = PrAppPopupSide_Below};
        UiElement menu = f.builder.popup({.from = trigger, .key = 1, .placement = below});
        menu.w(100).h(80);
        UiElement item = f.builder.div(menu).w(100).h(20);
        if (subOpen) {
            PrAppPopupPlacement after{.anchor = PrRect{120, 40, 120, 60}, .side = PrAppPopupSide_After};
            UiElement sub = f.builder.popup({.from = item, .key = 2, .placement = after});
            sub.w(100).h(80);
            if (sub.dismissed(item))
                subOpen = false;
        }
        if (menu.dismissed(trigger))
            menuOpen = false;
    };
    f.frame();
    f.frame();
    // A press in the submenu keeps both open. A press outside both closes both.
    f.press(170, 80);
    f.frame();
    CHECK(subOpen);
    CHECK(menuOpen);
    f.press(600, 500);
    f.frame();
    CHECK_FALSE(subOpen);
    CHECK_FALSE(menuOpen);
}

TEST_CASE("a dialog is centered over a scrim that takes the pointer, takes focus, and is dismissed by Escape or the scrim") {
    ElementFixture f;
    bool open = true;
    bool underClicked = false;
    PrLayoutNode content = kPrLayoutNodeNone;
    f.build = [&] {
        UiElement area = f.builder.div(f.root).w(800).h(600);
        underClicked = underClicked || area.clicked();
        content = kPrLayoutNodeNone;
        if (!open)
            return;
        UiElement dialog = f.builder.dialog(area, 9, PrColor{0, 0, 0, 0.5f});
        dialog.w(200).h(100);
        content = dialog;
        if (dialog.dismissed(kPrLayoutNodeNone))
            open = false;
    };
    f.frame();
    f.frame();
    PrRect r = f.bounds(content);
    CHECK(r.left == 300);
    CHECK(r.top == 250);
    CHECK(prUiFocus(f.ui) == content);
    // A press inside keeps it open. Escape closes it.
    f.press(400, 300);
    f.frame();
    CHECK(open);
    f.key(PrAppKey_Escape);
    f.frame();
    CHECK_FALSE(open);
    // A press on the scrim closes it, and does not reach what is beneath.
    open = true;
    f.frame();
    f.frame();
    f.press(20, 20);
    f.frame();
    CHECK_FALSE(open);
    CHECK_FALSE(underClicked);
}

TEST_CASE("an object kept on a node is made once, lasts while rounds ask for it, and is destroyed when they stop") {
    ElementFixture f;
    bool ask = true;
    uint32_t seen = 0;
    f.build = [&] {
        UiElement box = f.builder.div(f.root).size(10);
        if (!ask)
            return;
        Counted& counted = f.builder.object<Counted>(box);
        seen = counted.value;
        counted.value += 1;
    };
    f.frame(1000.0 / 60, 1);
    f.frame(1000.0 / 60, 1);
    CHECK(seen == 8);
    CHECK(Counted::made == 1);
    CHECK(Counted::destroyed == 0);
    ask = false;
    f.frame(1000.0 / 60, 1);
    f.frame(1000.0 / 60, 1);
    CHECK(Counted::destroyed == 1);
}

TEST_CASE("a movable element keeps its node, its descendants and their state as it moves to another parent") {
    ElementFixture f;
    bool second = false;
    PrLayoutNode panel = kPrLayoutNodeNone;
    PrLayoutNode inner = kPrLayoutNodeNone;
    uint32_t* counter = nullptr;
    f.build = [&] {
        UiElement a = f.builder.div(f.root, 1).size(100);
        UiElement b = f.builder.div(f.root, 2).size(100);
        UiElement p = f.builder.movable(second ? b : a, 77).size(50);
        panel = p;
        UiElement i = f.builder.div(p, 3).size(10);
        inner = i;
        counter = &f.builder.state<uint32_t>(i);
        *counter += 1;
    };
    f.frame(1000.0 / 60, 1);
    PrLayoutNode wasPanel = panel;
    PrLayoutNode wasInner = inner;
    second = true;
    f.frame(1000.0 / 60, 1);
    CHECK(panel == wasPanel);
    CHECK(inner == wasInner);
    CHECK(*counter == 2);
    CHECK(prLayoutNodeParent(f.tree, panel) == prLayoutNodeLastChild(f.tree, f.root));
}

TEST_CASE("a popup that takes no focus leaves it where it is, as a combo box's list leaves it in the field") {
    ElementFixture f;
    PrLayoutNode field = kPrLayoutNodeNone;
    PrLayoutNode content = kPrLayoutNodeNone;
    bool open = false;
    f.build = [&] {
        UiElement from = f.builder.div(f.root).w(100).h(40).focusable();
        field = from;
        content = kPrLayoutNodeNone;
        if (!open)
            return;
        PrAppPopupPlacement placement{.anchor = PrRect{0, 40, 100, 40}, .side = PrAppPopupSide_Below};
        content = f.builder.popup({.from = from, .key = 7, .placement = placement, .takesFocus = false}).w(100).h(60);
    };
    f.frame();
    f.press(50, 20);
    f.frame();
    REQUIRE(prUiFocus(f.ui) == field);
    open = true;
    f.frame();
    f.frame();
    REQUIRE(content != kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == field);
}

TEST_CASE("a gradient mixes in the space and along the hues that it names") {
    ElementFixture f;
    PrLayoutNode plain = kPrLayoutNodeNone;
    PrLayoutNode hues = kPrLayoutNodeNone;
    f.build = [&] {
        plain = f.builder.div(f.root).size(10).bgLinear(90, PrColor{1, 0, 0, 1}, PrColor{0, 0, 1, 1});
        hues = f.builder.div(f.root).size(10).bgLinear(90, PrColor{1, 0, 0, 1}, PrColor{1, 0, 0, 1})
            .bgInterpolation(PrColorSpace_Hsl, PrColorHueMethod_Longer);
    };
    f.frame();
    PrLayoutBackgroundLayer layer = prLayoutBackgroundLayer(f.tree, f.decoration(plain).backgroundLayers, 0);
    CHECK(layer.gradient.space == PrColorSpace_Oklab);
    layer = prLayoutBackgroundLayer(f.tree, f.decoration(hues).backgroundLayers, 0);
    CHECK(layer.gradient.space == PrColorSpace_Hsl);
    CHECK(layer.gradient.hueMethod == PrColorHueMethod_Longer);
}

TEST_CASE("a gradient goes through its stops, at their places or halfway between, and a later gradient replaces it") {
    ElementFixture f;
    PrLayoutNode three = kPrLayoutNodeNone;
    PrLayoutNode replaced = kPrLayoutNodeNone;
    f.build = [&] {
        const UiColorStop stops[] = {{PrColor{1, 0, 0, 1}}, {PrColor{0, 1, 0, 1}, 0.25f}, {PrColor{0, 0, 1, 1}}};
        three = f.builder.div(f.root).size(10).bgLinear(135, stops);
        replaced = f.builder.div(f.root).size(10).bgLinear(90, stops).bgRadial(PrColor{1, 1, 1, 1}, PrColor{});
    };
    f.frame();
    PrLayoutBackgroundLayer layer = prLayoutBackgroundLayer(f.tree, f.decoration(three).backgroundLayers, 0);
    REQUIRE(layer.gradient.stopCount == 3);
    CHECK(layer.gradient.angle == 135);
    CHECK(layer.gradient.stops[0].position.bits == prLayoutLengthAuto().bits);
    CHECK(prLayoutWordKind(layer.gradient.stops[1].position.bits) == PrLayoutWordKind_Percent);
    CHECK(prLayoutWordPercentValue(layer.gradient.stops[1].position.bits) == doctest::Approx(25));
    CHECK(prColorFromColor16(layer.gradient.stops[2].color).b == doctest::Approx(1));
    layer = prLayoutBackgroundLayer(f.tree, f.decoration(replaced).backgroundLayers, 0);
    CHECK(layer.gradient.kind == PrLayoutGradientKind_Radial);
    CHECK(layer.gradient.stopCount == 2);
}

TEST_CASE("an image in the background is upright, and its natural size is that of what it shows") {
    ElementFixture f;
    // A picture of 40 by 20 texels, stored transposed, so that it shows 20 wide and 40 tall.
    PrTextureSourceDesc desc{
        .texture = prTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{40, 20}, PrTextureAlpha_None),
        .read = [](void* PR_NULLABLE, PrTextureRead* read) { prTextureReadComplete(read, PrStatus_Ok); },
    };
    desc.texture.orientation = PrTextureOrientationFlag_Transpose;
    const PrTextureSource* picture = prTextureSourceCreate(&desc);
    PrLayoutNode cover = kPrLayoutNodeNone;
    f.build = [&] { cover = f.builder.div(f.root).size(30).bgImage(picture).bgCover().bgCenter().node(); };
    f.frame();
    PrLayoutBackgroundLayer layer = prLayoutBackgroundLayer(f.tree, f.decoration(cover).backgroundLayers, 0);
    CHECK(layer.kind == PrLayoutImageKind_Image);
    CHECK(layer.upright);
    CHECK(prLayoutUnitToPx(layer.natural.width) == 20);
    CHECK(prLayoutUnitToPx(layer.natural.height) == 40);
    prTextureSourceRelease(picture);
}

TEST_CASE("a popup floats against its anchor, takes focus when it opens, and is dismissed by Escape or a press outside") {
    ElementFixture f;
    bool open = true;
    uint32_t opened = 0;
    PrLayoutNode content = kPrLayoutNodeNone;
    f.build = [&] {
        UiElement from = f.builder.div(f.root).w(100).h(40);
        content = kPrLayoutNodeNone;
        if (!open)
            return;
        PrAppPopupPlacement placement{
            .anchor = PrRect{20, 30, 20, 30},
            .side = PrAppPopupSide_Below,
            .align = PrAppPopupAlign_Start,
        };
        UiElement popup = f.builder.popup({.from = from, .key = 7, .placement = placement});
        popup.w(120).h(60);
        content = popup;
        if (popup.dismissed(from)) {
            open = false;
            opened += 1;
        }
    };
    f.frame();
    f.frame();
    PrRect placed = f.bounds(content);
    CHECK(placed.left == 20);
    CHECK(placed.top == 30);
    CHECK(width(placed) == 120);
    CHECK(prUiIsFocusWithin(f.ui, content));
    // Escape reaches the popup, which has focus, and dismisses it.
    f.key(PrAppKey_Escape);
    f.frame();
    CHECK_FALSE(open);
    // When the popup opens again, it takes focus again. A press outside the popup and outside the node of its anchor
    // dismisses it.
    open = true;
    f.frame();
    f.frame();
    CHECK(prUiIsFocusWithin(f.ui, content));
    f.press(300, 300);
    f.frame();
    CHECK_FALSE(open);
    CHECK(opened == 2);
}

TEST_CASE("an element's transform composes in a fixed order whatever order its calls come in") {
    ElementFixture f;
    PrLayoutNode shuffled = kPrLayoutNodeNone;
    PrLayoutNode ordered = kPrLayoutNodeNone;
    PrLayoutNode percent = kPrLayoutNodeNone;
    f.build = [&] {
        shuffled = f.builder.div(f.root).size(10).scale(2).skewX(10).translateX(30).rotate(45).rotate(90);
        ordered = f.builder.div(f.root).size(10).translateX(30).rotate(90).scale(2).skewX(10);
        percent = f.builder.div(f.root).size(10).translate(uiPct(50), uiPct(-25));
    };
    f.frame();
    auto effect = [&](PrLayoutNode node) {
        return prLayoutEffectStyleRecord(f.tree, f.record(node).groups[PrLayoutGroup_Effect]);
    };
    PrLayoutTransform a = effect(shuffled).transform;
    PrLayoutTransform b = effect(ordered).transform;
    CHECK(prMemEquals(&a, &b, sizeof a));
    // The translation applies after the rotation and scale, so it moves the element along the parent's axes.
    CHECK(a.matrix.m[0][3] == doctest::Approx(30));
    CHECK(a.matrix.m[1][3] == doctest::Approx(0));
    // A rotation of 90 degrees takes x to y.
    CHECK(a.matrix.m[1][0] == doctest::Approx(2));
    PrLayoutTransform p = effect(percent).transform;
    CHECK(p.perWidth[0] == doctest::Approx(0.5f));
    CHECK(p.perHeight[1] == doctest::Approx(-0.25f));
    CHECK(f.box(percent).transformed == 1);
}

TEST_CASE("sides and corners named for the inline axis resolve by the element's direction, its own or inherited") {
    ElementFixture f;
    PrLayoutNode ltr = kPrLayoutNodeNone;
    PrLayoutNode rtl = kPrLayoutNodeNone;
    PrLayoutNode inherits = kPrLayoutNodeNone;
    f.build = [&] {
        ltr = f.builder.div(f.root).ps(4).me(6).roundedSs(3).borderS(2);
        rtl = f.builder.div(f.root).ps(4).me(6).roundedSs(3).borderS(2).rtl();
        UiElement parent = f.builder.div(f.root).rtl();
        inherits = f.builder.div(parent).ps(4);
    };
    f.frame();
    PrLayoutBoxStyle box = f.box(ltr);
    CHECK(box.padding[PrRectSide_Left].bits == prLayoutLengthPx(4).bits);
    CHECK(box.margin[PrRectSide_Right].bits == prLayoutLengthPx(6).bits);
    CHECK(box.border[PrRectSide_Left].raw == prLayoutUnitFromPx(2).raw);
    CHECK(f.decoration(ltr).radii[PrRectCorner_TopLeft * 2].bits == prLayoutLengthPx(3).bits);
    box = f.box(rtl);
    CHECK(box.padding[PrRectSide_Right].bits == prLayoutLengthPx(4).bits);
    CHECK(box.padding[PrRectSide_Left].bits == prLayoutLengthPx(0).bits);
    CHECK(box.margin[PrRectSide_Left].bits == prLayoutLengthPx(6).bits);
    CHECK(box.border[PrRectSide_Right].raw == prLayoutUnitFromPx(2).raw);
    CHECK(f.decoration(rtl).radii[PrRectCorner_TopRight * 2].bits == prLayoutLengthPx(3).bits);
    CHECK(f.box(inherits).padding[PrRectSide_Right].bits == prLayoutLengthPx(4).bits);
}

TEST_CASE("the space and the divide between children start each child's style after the first, which overrides them") {
    ElementFixture f;
    PrLayoutNode children[3] = {};
    PrLayoutNode overrides = kPrLayoutNodeNone;
    f.build = [&] {
        UiElement list = f.builder.div(f.root).spaceY(8).divideY(1).divideColor(PrColor{1, 0, 0, 1});
        for (PrLayoutNode& child : children)
            child = f.builder.div(list).h(10);
        overrides = f.builder.div(list).h(10).mt(2);
    };
    f.frame();
    CHECK(f.box(children[0]).margin[PrRectSide_Top].bits == prLayoutLengthPx(0).bits);
    CHECK(f.box(children[0]).border[PrRectSide_Top].raw == 0);
    for (uint32_t i = 1; i < 3; ++i) {
        CHECK(f.box(children[i]).margin[PrRectSide_Top].bits == prLayoutLengthPx(8).bits);
        CHECK(f.box(children[i]).border[PrRectSide_Top].raw == prLayoutUnitFromPx(1).raw);
        CHECK(sameColor(f.decoration(children[i]).borderColor[PrRectSide_Top], PrColor{1, 0, 0, 1}));
    }
    CHECK(f.box(overrides).margin[PrRectSide_Top].bits == prLayoutLengthPx(2).bits);
    CHECK(f.bounds(children[1]).top == f.bounds(children[0]).top + 18);
}

TEST_CASE("a memo after the first child of a spaced parent takes the space, and is built again when it moves first") {
    ElementFixture f;
    Builds builds;
    bool first = false;
    PrLayoutNode cell = kPrLayoutNodeNone;
    f.build = [&] {
        UiElement list = f.builder.div(f.root).spaceY(8);
        if (!first)
            f.builder.div(list).h(10);
        cell = f.builder.memo(list, TestCell{.builds = &builds, .value = 1}).node();
    };
    f.frame();
    CHECK(f.box(cell).margin[PrRectSide_Top].bits == prLayoutLengthPx(8).bits);
    uint32_t built = builds.rows;
    f.frame();
    CHECK(builds.rows == built);
    first = true;
    f.frame();
    CHECK(builds.rows == built + 1);
    CHECK(f.box(cell).margin[PrRectSide_Top].bits == prLayoutLengthPx(0).bits);
}

TEST_CASE("an element's ops for its place apply where it is first, last, odd or even among its parent's children") {
    ElementFixture f;
    PrLayoutNode children[4] = {};
    f.build = [&] {
        UiElement list = f.builder.div(f.root);
        for (PrLayoutNode& child : children) {
            UiElement e = f.builder.div(list).h(10);
            e.first().mt(1);
            e.notFirst().mt(2);
            e.last().mb(3);
            e.notLast().mb(4);
            e.odd().pl(5);
            e.even().pl(6);
            child = e;
        }
    };
    f.frame();
    auto check = [&](PrLayoutNode node, float top, float bottom, float left) {
        PrLayoutBoxStyle box = f.box(node);
        CHECK(box.margin[PrRectSide_Top].bits == prLayoutLengthPx(top).bits);
        CHECK(box.margin[PrRectSide_Bottom].bits == prLayoutLengthPx(bottom).bits);
        CHECK(box.padding[PrRectSide_Left].bits == prLayoutLengthPx(left).bits);
    };
    check(children[0], 1, 4, 5);
    check(children[1], 2, 4, 6);
    check(children[2], 2, 4, 5);
    check(children[3], 2, 3, 6);
}

TEST_CASE("the ops that an element gives its children apply after each child's own, where the child is") {
    ElementFixture f;
    PrLayoutNode children[3] = {};
    f.build = [&] {
        UiElement list = f.builder.div(f.root);
        list.children().notFirst().mt(7);
        list.children().notLast().borderB(2);
        for (PrLayoutNode& child : children)
            child = f.builder.div(list).h(10).mt(1);
        // A child styled again after its siblings keeps its place, and its parent's ops still follow its own.
        UiElement(&f.builder, children[1]).mt(3).borderB(5);
    };
    f.frame();
    CHECK(f.box(children[0]).margin[PrRectSide_Top].bits == prLayoutLengthPx(1).bits);
    CHECK(f.box(children[1]).margin[PrRectSide_Top].bits == prLayoutLengthPx(7).bits);
    CHECK(f.box(children[2]).margin[PrRectSide_Top].bits == prLayoutLengthPx(7).bits);
    CHECK(f.box(children[0]).border[PrRectSide_Bottom].raw == prLayoutUnitFromPx(2).raw);
    CHECK(f.box(children[1]).border[PrRectSide_Bottom].raw == prLayoutUnitFromPx(2).raw);
    CHECK(f.box(children[2]).border[PrRectSide_Bottom].raw == 0);
}

TEST_CASE("an element's overflow and cursor apply where its place says, as its other ops do") {
    ElementFixture f;
    PrLayoutNode list = kPrLayoutNodeNone;
    PrLayoutNode children[3] = {};
    f.build = [&] {
        UiElement parent = f.builder.div(f.root).flexCol();
        parent.children().overflowYAuto();
        parent.children().last().cursorPointer();
        list = parent;
        for (PrLayoutNode& child : children)
            child = f.builder.div(parent).h(20);
    };
    f.frame();
    // The children take the wheel, and the parent does not.
    CHECK((prUiFlags(f.ui, list) & PrUiFlag_Scrollable) == 0);
    for (PrLayoutNode child : children)
        CHECK((prUiFlags(f.ui, child) & PrUiFlag_Scrollable) != 0);
    // The last child alone shows the pointer's hand.
    f.move(5, 50);
    f.frame();
    CHECK(prUiOutput(f.ui).cursor == PrAppCursor_Hand);
    f.move(5, 10);
    f.frame();
    CHECK(prUiOutput(f.ui).cursor == PrAppCursor_Arrow);
}

TEST_CASE("a kept memo's root takes the ops of its place as its siblings come and go, with no build") {
    ElementFixture f;
    Builds builds;
    bool before = false;
    bool after = false;
    PrLayoutNode cell = kPrLayoutNodeNone;
    f.build = [&] {
        UiElement list = f.builder.div(f.root);
        list.children().notFirst().mt(7);
        list.children().notLast().borderB(2);
        if (before)
            f.builder.div(list).h(10);
        cell = f.builder.memo(list, TestCell{.builds = &builds, .value = 1}, 1).node();
        if (after)
            f.builder.div(list).h(10);
    };
    f.frame();
    CHECK(f.box(cell).margin[PrRectSide_Top].bits == prLayoutLengthPx(0).bits);
    CHECK(f.box(cell).border[PrRectSide_Bottom].raw == 0);
    uint32_t built = builds.rows;
    before = true;
    after = true;
    f.frame();
    CHECK(builds.rows == built);
    CHECK(f.box(cell).margin[PrRectSide_Top].bits == prLayoutLengthPx(7).bits);
    CHECK(f.box(cell).border[PrRectSide_Bottom].raw == prLayoutUnitFromPx(2).raw);
    after = false;
    f.frame();
    CHECK(builds.rows == built);
    CHECK(f.box(cell).border[PrRectSide_Bottom].raw == 0);
}

// A memo whose root holds a block that inherits the root's text.
struct TestLabel {
    Builds* builds;
    uint32_t value;
    bool operator==(const TestLabel&) const = default;

    void build(UiBuilder& ui, UiElement root) const {
        ++builds->rows;
        ui.div(root).h(10);
    }
};

TEST_CASE("an op for the last child reaches what the child's descendants inherit, as children come and go") {
    ElementFixture f;
    constexpr PrColor kRed{1, 0, 0, 1};
    constexpr PrColor kBlue{0, 0, 1, 1};
    uint32_t count = 2;
    PrLayoutNode inner[3] = {};
    f.build = [&] {
        UiElement list = f.builder.div(f.root);
        list.children().last().textColor(kRed);
        for (uint32_t i = 0; i < count; ++i)
            inner[i] = f.builder.div(f.builder.div(list)).h(10);
    };
    f.frame();
    CHECK(sameColor(f.color(inner[0]).color, kBlue));
    CHECK(sameColor(f.color(inner[1]).color, kRed));
    // A child that comes after the last takes its place in the same frame, and the one before it gives it up.
    count = 3;
    f.frame();
    CHECK(sameColor(f.color(inner[1]).color, kBlue));
    CHECK(sameColor(f.color(inner[2]).color, kRed));
    count = 2;
    f.frame();
    CHECK(sameColor(f.color(inner[1]).color, kRed));
}

TEST_CASE("a kept memo whose place changes what its descendants inherit builds again, and one whose place does not is kept") {
    ElementFixture f;
    constexpr PrColor kRed{1, 0, 0, 1};
    constexpr PrColor kBlue{0, 0, 1, 1};
    Builds builds;
    bool before = false;
    bool after = false;
    PrLayoutNode cell = kPrLayoutNodeNone;
    f.build = [&] {
        UiElement list = f.builder.div(f.root);
        list.children().last().textColor(kRed);
        list.children().first().mt(4);
        if (before)
            f.builder.div(list).h(10);
        cell = f.builder.memo(list, TestLabel{.builds = &builds, .value = 1}, 1).node();
        if (after)
            f.builder.div(list).h(10);
    };
    auto label = [&] { return prLayoutNodeFirstChild(f.tree, cell); };
    f.frame();
    CHECK(sameColor(f.color(label()).color, kRed));
    uint32_t built = builds.rows;
    after = true;
    f.frame();
    CHECK(builds.rows == built + 1);
    CHECK(sameColor(f.color(cell).color, kBlue));
    CHECK(sameColor(f.color(label()).color, kBlue));
    // A place that changes none of what the root's descendants inherit keeps the memo.
    before = true;
    f.frame();
    CHECK(builds.rows == built + 1);
    CHECK(f.box(cell).margin[PrRectSide_Top].bits == prLayoutLengthPx(0).bits);
    after = false;
    f.frame();
    CHECK(builds.rows == built + 2);
    CHECK(sameColor(f.color(label()).color, kRed));
}

TEST_CASE("backdrop filters apply in a fixed order, and a drop shadow follows the element's filters in its text color") {
    ElementFixture f;
    PrLayoutNode glass = kPrLayoutNodeNone;
    PrLayoutNode shadowed = kPrLayoutNodeNone;
    f.build = [&] {
        glass =
            f.builder.div(f.root).size(10).backdropSepia(0.5f).backdropOpacity(0.8f).backdropBlur(uiBlur(UiSize_Md));
        shadowed = f.builder.div(f.root).size(10).dropShadow(0, 3, 1.5f).grayscale();
    };
    f.frame();
    auto compositing = [&](PrLayoutNode node) {
        return prLayoutCompositingStyleRecord(f.tree, f.record(node).groups[PrLayoutGroup_Compositing]);
    };
    PrLayoutFilter backdrop[] = {
        {.kind = PrLayoutFilterKind_Blur, .amount = 12},
        {.kind = PrLayoutFilterKind_Opacity, .amount = 0.8f},
        {.kind = PrLayoutFilterKind_Sepia, .amount = 0.5f},
    };
    CHECK(compositing(glass).backdrop == prLayoutFilterIntern(f.tree, backdrop, 3));
    PrLayoutFilter filters[] = {
        {.kind = PrLayoutFilterKind_Grayscale, .amount = 1},
        {
            .kind = PrLayoutFilterKind_DropShadow,
            .offset = PrVec2{0, 3},
            .sigma = 1.5f,
            .color = prColor16FromColor(PrColor{0, 0, 1, 1}),
        },
    };
    CHECK(compositing(shadowed).filter == prLayoutFilterIntern(f.tree, filters, 2));
}

TEST_CASE("a transition moves only the properties that it names, after its delay") {
    ElementFixture f;
    float target = 10;
    PrLayoutNode colors = kPrLayoutNodeNone;
    PrLayoutNode all = kPrLayoutNodeNone;
    f.build = [&] {
        colors = f.builder.div(f.root).h(10).w(target).opacity(target / 100).transition().duration(1000);
        all = f.builder.div(f.root).h(10).w(target).transitionAll().duration(1000).delay(500);
    };
    f.frame();
    target = 90;
    f.frame(0);
    f.frame(250);
    // The default transition leaves the width to change at once, and moves the opacity.
    CHECK(width(f.bounds(colors)) == 90);
    float opacity = prLayoutEffectStyleRecord(f.tree, f.record(colors).groups[PrLayoutGroup_Effect]).opacity;
    CHECK(opacity > 0.1f);
    CHECK(opacity < 0.9f);
    // The delayed transition holds the width until its delay passes.
    CHECK(width(f.bounds(all)) == 10);
    f.frame(500);
    CHECK(width(f.bounds(all)) > 10);
    CHECK(width(f.bounds(all)) < 90);
    f.frame(1000);
    CHECK(width(f.bounds(all)) == 90);
}

TEST_CASE("the glyphs of numbers compose with those inherited, and letter spacing in em scales with the font size") {
    UiFixture f;
    UiResources resources(nullptr);
    UiBuilder builder{{.ui = f.ui, .resources = &resources}};
    PrLayoutNode parent = kPrLayoutNodeNone;
    PrLayoutNode child = kPrLayoutNodeNone;
    PrLayoutNode normal = kPrLayoutNodeNone;
    PrLayoutNode both = kPrLayoutNodeNone;
    PrLayoutNode spaced = kPrLayoutNodeNone;
    f.build = [&] {
        UiElement p = builder.div(f.root).tabularNums();
        parent = p;
        child = builder.div(p).slashedZero();
        normal = builder.div(p).normalNums();
        both = builder.div(f.root).slashedZero().tabularNums();
        spaced = builder.div(f.root).textSize(20).trackingEm(0.05f);
    };
    f.frame();
    auto font = [&](PrLayoutNode node) {
        PrLayoutStyle record = prLayoutStyleRecord(f.tree, prLayoutNodeStyle(f.tree, node));
        return prLayoutFontStyleRecord(f.tree, record.groups[PrLayoutGroup_Font]);
    };
    CHECK(font(parent).features != nullptr);
    CHECK(font(child).features != font(parent).features);
    CHECK(font(child).features == font(both).features);
    CHECK(font(normal).features == nullptr);
    CHECK(font(spaced).letterSpacing == doctest::Approx(1));
}

TEST_CASE("a path element in the current color draws in its element's text color") {
    UiFixture f;
    UiResources resources(nullptr);
    UiBuilder builder{{.ui = f.ui, .resources = &resources}};
    PrLayoutNode icon = kPrLayoutNodeNone;
    PrColor text{0, 1, 0, 1};
    const UiPathPart parts[] = {{"M2 2L22 22", 2}};
    f.build = [&] {
        UiElement parent = builder.div(f.root).textColor(PrColor{1, 0, 0, 1});
        UiPath drawn{.parts = parts, .viewBox = PrVec2{24, 24}, .currentColor = true};
        icon = builder.path(parent, drawn).size(14).textColor(text);
    };
    f.frame();
    PrLayoutContent content = prLayoutNodeContent(f.tree, icon);
    REQUIRE(content.kind == PrLayoutContentKind_Path);
    CHECK(sameColor(content.path.color, text));
}

TEST_CASE("a border of no style takes no room, and its style and width set the sides that they name") {
    ElementFixture f;
    PrLayoutNode none = kPrLayoutNodeNone;
    PrLayoutNode dashed = kPrLayoutNodeNone;
    f.build = [&] {
        none = f.builder.div(f.root).border(2).borderNone();
        dashed = f.builder.div(f.root).border(2).borderStyle(PrDrawBorderStyle_Dashed, PrUiSideFlag_Y);
    };
    f.frame();
    CHECK(f.box(none).border[PrRectSide_Top].raw == 0);
    CHECK(f.decoration(none).borderStyle[PrRectSide_Top] == PrDrawBorderStyle_None);
    CHECK(f.decoration(dashed).borderStyle[PrRectSide_Top] == PrDrawBorderStyle_Dashed);
    CHECK(f.decoration(dashed).borderStyle[PrRectSide_Left] == PrDrawBorderStyle_Solid);
}

TEST_CASE("a mask gradient masks the element, and columns flow its content") {
    ElementFixture f;
    PrLayoutNode masked = kPrLayoutNodeNone;
    PrLayoutNode flowed = kPrLayoutNodeNone;
    f.build = [&] {
        const UiColorStop stops[] = {{PrColor{0, 0, 0, 1}}, {PrColor{}}};
        masked = f.builder.div(f.root).size(10).maskLinear(180, stops).maskLuminance();
        flowed = f.builder.div(f.root).columns(2).breakInside(PrLayoutBreakInside_Avoid);
    };
    f.frame();
    PrLayoutCompositingStyle compositing =
        prLayoutCompositingStyleRecord(f.tree, f.record(masked).groups[PrLayoutGroup_Compositing]);
    CHECK(compositing.mask != kPrLayoutMaskNone);
    PrLayoutTableStyle table = prLayoutTableStyleRecord(f.tree, f.record(flowed).groups[PrLayoutGroup_Table]);
    CHECK(table.fragmentation.columnCount == 2);
    CHECK(table.fragmentation.breakInside == PrLayoutBreakInside_Avoid);
}

TEST_CASE("a background's layers stack from the top down, each its own gradient with its shape, hints and repetition") {
    ElementFixture f;
    PrLayoutNode layered = kPrLayoutNodeNone;
    f.build = [&] {
        const UiColorStop top[] = {{PrColor{1, 0, 0, 1}}, uiHint(0.25f), {PrColor{0, 0, 1, 1}, 0.5f}};
        const UiColorStop under[] = {{PrColor{1, 1, 1, 1}}, {PrColor{}}};
        layered = f.builder.div(f.root).size(10).bgLinearTo(PrLayoutGradientCorner_TopRight, top, true).bgLayer()
            .bgRadial(under).bgRadialShape(PrLayoutRadialShape_Circle, PrLayoutRadialExtent_ClosestSide)
            .bgGradientCenter(uiPct(25), uiPct(75));
    };
    f.frame();
    PrLayoutBackgroundIndex layers = f.decoration(layered).backgroundLayers;
    REQUIRE(prLayoutBackgroundLayerCount(f.tree, layers) == 2);
    PrLayoutGradient linear = prLayoutBackgroundLayer(f.tree, layers, 0).gradient;
    CHECK(linear.kind == PrLayoutGradientKind_Linear);
    CHECK(linear.corner == PrLayoutGradientCorner_TopRight);
    CHECK(linear.repeating);
    REQUIRE(linear.stopCount == 3);
    CHECK(linear.stops[1].kind == PrLayoutColorStopKind_Hint);
    CHECK(prLayoutWordPercentValue(linear.stops[1].position.bits) == doctest::Approx(25));
    PrLayoutGradient radial = prLayoutBackgroundLayer(f.tree, layers, 1).gradient;
    CHECK(radial.kind == PrLayoutGradientKind_Radial);
    CHECK(!radial.repeating);
    CHECK(radial.shape == PrLayoutRadialShape_Circle);
    CHECK(radial.extent == PrLayoutRadialExtent_ClosestSide);
    CHECK(prLayoutWordPercentValue(radial.centerX.bits) == doctest::Approx(25));
    CHECK(prLayoutWordPercentValue(radial.centerY.bits) == doctest::Approx(75));
}

TEST_CASE("a mask's layers composite as each says, and a layer's operator and clip make another mask") {
    ElementFixture f;
    PrLayoutNode one = kPrLayoutNodeNone;
    PrLayoutNode two = kPrLayoutNodeNone;
    PrLayoutNode excluded = kPrLayoutNodeNone;
    PrLayoutNode unclipped = kPrLayoutNodeNone;
    f.build = [&] {
        const UiColorStop stops[] = {{PrColor{0, 0, 0, 1}}, {PrColor{}}};
        one = f.builder.div(f.root).size(10).maskLinear(180, stops);
        two = f.builder.div(f.root).size(10).maskLinear(180, stops).maskLayer().maskRadial(stops);
        excluded = f.builder.div(f.root).size(10).maskLinear(180, stops).maskLayer().maskRadial(stops)
            .maskComposite(PrDrawComposite_Xor);
        unclipped = f.builder.div(f.root).size(10).maskLinear(180, stops).maskNoClip();
    };
    f.frame();
    auto mask = [&](PrLayoutNode node) {
        return prLayoutCompositingStyleRecord(f.tree, f.record(node).groups[PrLayoutGroup_Compositing]).mask;
    };
    CHECK(mask(one) != kPrLayoutMaskNone);
    CHECK(mask(two) != mask(one));
    CHECK(mask(excluded) != mask(two));
    CHECK(mask(unclipped) != mask(one));
}

TEST_CASE("a grid item takes the lines of the area that its grid's template names, and a named line") {
    ElementFixture f;
    PrLayoutNode side = kPrLayoutNodeNone;
    PrLayoutNode main = kPrLayoutNodeNone;
    f.build = [&] {
        PrLayoutName sideName = prLayoutNameIntern(f.tree, PR_SV("side"));
        PrLayoutName mainName = prLayoutNameIntern(f.tree, PR_SV("main"));
        // The template's areas: a side column and a main column, each two rows tall.
        const PrLayoutGridArea areas[] = {
            {.name = sideName, .rowStart = 0, .rowEnd = 2, .columnStart = 0, .columnEnd = 1},
            {.name = mainName, .rowStart = 0, .rowEnd = 2, .columnStart = 1, .columnEnd = 2},
        };
        UiElement grid = f.builder.div(f.root).w(300).gridCols(2).gridRows(2).gap(0)
            .gridAreas({.rowCount = 2, .columnCount = 2, .areas = areas, .areaCount = 2});
        main = f.builder.div(grid).h(10).gridArea(mainName);
        side = f.builder.div(grid).h(10).gridArea(sideName);
    };
    f.frame();
    CHECK(f.bounds(side).left == 0);
    CHECK(f.bounds(main).left == 150);
    CHECK(width(f.bounds(main)) == 150);
}

TEST_CASE("a container's type gives it the containment that its queries read, with what its own contain adds") {
    ElementFixture f;
    PrLayoutNode inlineSize = kPrLayoutNodeNone;
    PrLayoutNode size = kPrLayoutNodeNone;
    PrLayoutNode strict = kPrLayoutNodeNone;
    f.build = [&] {
        inlineSize = f.builder.div(f.root).container().containPaint();
        size = f.builder.div(f.root).containerSize().containIntrinsicSize(40, 20);
        strict = f.builder.div(f.root).containStrict();
    };
    f.frame();
    PrLayoutBoxStyle box = f.box(inlineSize);
    CHECK(box.containerType == PrLayoutContainerType_InlineSize);
    CHECK(box.containInline);
    CHECK(!box.containBlock);
    CHECK(box.containPaint);
    box = f.box(size);
    CHECK(box.containerType == PrLayoutContainerType_Size);
    CHECK(box.containInline);
    CHECK(box.containBlock);
    CHECK(prLayoutUnitToPx(prLayoutWordPxValue(box.containIntrinsicWidth.bits)) == 40);
    box = f.box(strict);
    CHECK(box.containerType == PrLayoutContainerType_Normal);
    CHECK(box.containInline);
    CHECK(box.containBlock);
    CHECK(box.containLayout);
    CHECK(box.containPaint);
}

TEST_CASE("an element's clip path, clip margin, column rule and corner shape reach its record") {
    ElementFixture f;
    PrLayoutNode clipped = kPrLayoutNodeNone;
    PrLayoutNode ruled = kPrLayoutNodeNone;
    f.build = [&] {
        clipped = f.builder.div(f.root).size(10).overflowClip().overflowClipMargin(4, PrLayoutVisualBox_ContentBox)
            .clipPathBox(PrLayoutGeometryBox_PaddingBox).cornerSquircle();
        ruled = f.builder.div(f.root).columns(2).columnRule(2).columnFill(PrLayoutColumnFill_Auto);
    };
    f.frame();
    PrLayoutCompositingStyle compositing =
        prLayoutCompositingStyleRecord(f.tree, f.record(clipped).groups[PrLayoutGroup_Compositing]);
    CHECK(compositing.clipKind == PrLayoutClipKind_Box);
    CHECK(compositing.clipBox == PrLayoutGeometryBox_PaddingBox);
    PrLayoutBoxStyle box = f.box(clipped);
    CHECK(prLayoutUnitToPx(box.clipMargin[PrRectSide_Left]) == 4);
    CHECK(box.clipBox[PrRectSide_Bottom] == PrLayoutVisualBox_ContentBox);
    CHECK(f.decoration(clipped).cornerShapes[PrRectCorner_TopLeft] == 2);
    PrLayoutDecorationStyle decoration = f.decoration(ruled);
    CHECK(prLayoutUnitToPx(decoration.columnRuleWidth) == 2);
    CHECK(decoration.columnRuleStyle == PrDrawBorderStyle_Solid);
    CHECK(sameColor(decoration.columnRuleColor, PrColor{0, 0, 1, 1}));
    PrLayoutTableStyle table = prLayoutTableStyleRecord(f.tree, f.record(ruled).groups[PrLayoutGroup_Table]);
    CHECK(table.fragmentation.columnFill == PrLayoutColumnFill_Auto);
}

TEST_CASE("an element's word spacing, last-line alignment, writing mode and breaks reach its inherited text") {
    ElementFixture f;
    PrLayoutNode outer = kPrLayoutNodeNone;
    PrLayoutNode inner = kPrLayoutNodeNone;
    f.build = [&] {
        outer = f.builder.div(f.root).textSize(20).wordSpacingEm(0.5f).textAlignLast(PrLayoutTextAlign_Center)
            .writingMode(PrLayoutWritingMode_VerticalRl).orphans(3).widows(4)
            .indent(8, PrLayoutTextIndentFlag_EachLine);
        inner = f.builder.div(outer);
    };
    f.frame();
    PrLayoutFontStyle font = prLayoutFontStyleRecord(f.tree, f.record(inner).groups[PrLayoutGroup_Font]);
    CHECK(font.wordSpacing == doctest::Approx(10));
    CHECK(font.textAlignLast == PrLayoutTextAlign_Center);
    CHECK(font.writingMode == PrLayoutWritingMode_VerticalRl);
    CHECK(font.orphans == 3);
    CHECK(font.widows == 4);
    CHECK(font.textIndentFlags == PrLayoutTextIndentFlag_EachLine);
}

TEST_CASE("a style variant of another node's state applies while that node is in it") {
    ElementFixture f;
    PrLayoutNode group = kPrLayoutNodeNone;
    PrLayoutNode child = kPrLayoutNodeNone;
    f.build = [&] {
        group = f.builder.div(f.root).size(40);
        child = f.builder.div(group).size(10).bg(PrColor{0, 0, 0, 1}).hover(group, [](UiElement& e) {
            e.bg(PrColor{1, 1, 1, 1});
        });
    };
    f.frame();
    CHECK(sameColor(f.decoration(child).background, PrColor{0, 0, 0, 1}));
    f.move(30, 30);
    f.frame();
    CHECK(sameColor(f.decoration(child).background, PrColor{1, 1, 1, 1}));
}

TEST_CASE("an element's font takes its language and its axes, and its text asks shaping for its features") {
    // A set without fonts, which still gives each element a text font of its own, and which outlives the tree.
    struct Fonts {
        PrFontSet* set = prFontSetCreate(nullptr);
        ~Fonts() { prFontSetDestroy(set); }
    } fonts;
    UiFixture f;
    UiResources resources(fonts.set);
    UiBuilder builder{{.ui = f.ui, .resources = &resources}};
    constexpr uint32_t kOpsz = PR_FONT_TAG('o', 'p', 's', 'z');
    constexpr uint32_t kLiga = PR_FONT_TAG('l', 'i', 'g', 'a');
    PrLocale japanese = prLocaleFromTag("ja");
    PrLayoutNode plain = kPrLayoutNodeNone;
    PrLayoutNode sized = kPrLayoutNodeNone;
    PrLayoutNode sizedAgain = kPrLayoutNodeNone;
    PrLayoutNode inner = kPrLayoutNodeNone;
    f.build = [&] {
        plain = builder.span(f.root).text("plain");
        sized = builder.span(f.root).fontVariation(kOpsz, 12).text("sized");
        sizedAgain = builder.span(f.root).fontVariation(kOpsz, 12).text("sized");
        UiElement styled = builder.div(f.root).lang(japanese).fontFeature(kLiga, 0).smallCaps()
            .fontPosition(PrTextVariantPosition_Subscript).kerning(PrTextKerning_None).fontSynthesis(0);
        inner = builder.span(styled).text("inherited");
    };
    f.frame();
    auto font = [&](PrLayoutNode node) {
        PrLayoutStyle record = prLayoutStyleRecord(f.tree, prLayoutNodeStyle(f.tree, node));
        return prLayoutFontStyleRecord(f.tree, record.groups[PrLayoutGroup_Font]);
    };
    CHECK(font(sized).font != font(plain).font);
    CHECK(font(sized).font == font(sizedAgain).font);
    CHECK(font(plain).features == nullptr);
    PrLayoutFontStyle styled = font(inner);
    REQUIRE(styled.font != nullptr);
    CHECK(prTextFontLocale(styled.font) == japanese);
    const PrTextFeature off{.tag = kLiga, .value = 0, .start = 0, .end = UINT32_MAX};
    PrTextFeatureSetDesc desc{
        .caps = PrTextCaps_Small,
        .position = PrTextVariantPosition_Subscript,
        .kerning = PrTextKerning_None,
        .synthesis = 0,
        .features = &off,
        .featureCount = 1,
    };
    PrTextFeatureSet* expected = prTextFeatureSetCreate(&desc);
    CHECK(prTextFeatureSetEquals(styled.features, expected));
    prTextFeatureSetRelease(expected);
}

TEST_CASE("an element's spacing, justification, baselines, bidi, orientation and decoration inset reach its record") {
    ElementFixture f;
    PrLayoutNode text = kPrLayoutNodeNone;
    PrLayoutNode inline_ = kPrLayoutNodeNone;
    PrLayoutNode cells = kPrLayoutNodeNone;
    PrLayoutNode turned = kPrLayoutNodeNone;
    f.build = [&] {
        text = f.builder.div(f.root).wordSpacing(6).textJustifyBy(PrLayoutTextJustify_InterCharacter)
            .dominantBaseline(PrLayoutDominantBaseline_Central).textOrientation(PrLayoutTextOrientation_Upright)
            .underline().decorationInset(uiPct(10), 4);
        inline_ = f.builder.span(f.root).inlineBlock().baselineLast().bidiIsolate();
        cells = f.builder.div(f.root).table().emptyCellsHide();
        turned = f.builder.div(f.root).size(10).rotate(45).transformBox(PrLayoutTransformBox_ContentBox);
    };
    f.frame();
    PrLayoutFontStyle font = prLayoutFontStyleRecord(f.tree, f.record(text).groups[PrLayoutGroup_Font]);
    CHECK(font.wordSpacing == 6);
    CHECK(font.textJustify == PrLayoutTextJustify_InterCharacter);
    CHECK(font.dominantBaseline == PrLayoutDominantBaseline_Central);
    CHECK(font.textOrientation == PrLayoutTextOrientation_Upright);
    PrLayoutDecorationStyle decoration = f.decoration(text);
    CHECK(prLayoutWordPercentValue(decoration.textDecorationInset[0].bits) == doctest::Approx(10));
    CHECK(prLayoutUnitToPx(prLayoutWordPxValue(decoration.textDecorationInset[1].bits)) == 4);
    PrLayoutBoxStyle box = f.box(inline_);
    CHECK(box.baselineSource == PrLayoutBaselineSource_Last);
    CHECK(box.unicodeBidi == PrTextBidi_Isolate);
    CHECK(f.color(cells).emptyCells == PrLayoutEmptyCells_Hide);
    PrLayoutEffectStyle effect = prLayoutEffectStyleRecord(f.tree, f.record(turned).groups[PrLayoutGroup_Effect]);
    CHECK(effect.transformBox == PrLayoutTransformBox_ContentBox);
}

TEST_CASE("a grid item starts at a named line or spans to one, and implicit tracks repeat the auto track list") {
    ElementFixture f;
    PrLayoutNode named = kPrLayoutNodeNone;
    PrLayoutNode spanned = kPrLayoutNodeNone;
    PrLayoutNode implicit = kPrLayoutNodeNone;
    f.build = [&] {
        PrLayoutName middle = prLayoutNameIntern(f.tree, PR_SV("middle"));
        const PrLayoutGridTrack two[] = {
            {.min = prLayoutTrackBreadthPx(100), .max = prLayoutTrackBreadthPx(100)},
            {.min = prLayoutTrackBreadthPx(100), .max = prLayoutTrackBreadthPx(100)},
        };
        const PrLayoutGridLineName names[] = {{.line = 1, .name = middle}};
        UiElement grid = f.builder.div(f.root).w(300).gridCols({
            .tracks = two,
            .trackCount = 2,
            .names = names,
            .nameCount = 1,
        }).gap(0);
        named = f.builder.div(grid).h(10).colStart(prUiGridNamedLine(middle, 1)).rowStart(1);
        spanned = f.builder.div(grid).h(10).colStart(1).colEnd(prUiGridNamedSpan(middle, 1)).rowStart(2);

        const PrLayoutGridTrack one[] = {{.min = prLayoutTrackBreadthPx(50), .max = prLayoutTrackBreadthPx(50)}};
        const PrLayoutGridTrack autos[] = {
            {.min = prLayoutTrackBreadthPx(100), .max = prLayoutTrackBreadthPx(100)},
            {.min = prLayoutTrackBreadthPx(30), .max = prLayoutTrackBreadthPx(30)},
        };
        UiElement more = f.builder.div(f.root).w(300).gridCols({.tracks = one, .trackCount = 1}).gap(0)
            .autoCols({.tracks = autos, .trackCount = 2});
        implicit = f.builder.div(more).h(10).colStart(3);
    };
    f.frame();
    CHECK(f.bounds(named).left == 100);
    CHECK(width(f.bounds(spanned)) == 100);
    CHECK(f.bounds(implicit).left == 150);
    CHECK(width(f.bounds(implicit)) == 30);
}

TEST_CASE("a clip path clips to a basic shape in its box, and a mask's gradient takes its own shape and boxes") {
    ElementFixture f;
    PrLayoutNode circle = kPrLayoutNodeNone;
    PrLayoutNode masks[6] = {};
    PrLayoutNode radii = kPrLayoutNodeNone;
    f.build = [&] {
        PrLayoutShape shape = prLayoutShapeDefault();
        shape.kind = PrLayoutShapeKind_Circle;
        circle = f.builder.div(f.root).size(10).clipPath(shape, PrLayoutGeometryBox_ContentBox);
        const UiColorStop stops[] = {{PrColor{0, 0, 0, 1}}, {PrColor{}}};
        auto masked = [&] { return f.builder.div(f.root).size(10).maskRadial(stops); };
        masks[0] = masked();
        // A background's gradient ops leave the mask's alone.
        masks[1] = masked().bgRadialShape(PrLayoutRadialShape_Circle, PrLayoutRadialExtent_ClosestSide);
        masks[2] = masked().maskRadialShape(PrLayoutRadialShape_Circle, PrLayoutRadialExtent_ClosestSide);
        masks[3] = masked().maskGradientCenter(uiPct(10), uiPct(10)).maskInterpolation(PrColorSpace_Srgb);
        masks[4] = masked().maskClip(PrLayoutVisualBox_ContentBox);
        masks[5] = masked().maskOrigin(PrLayoutVisualBox_PaddingBox);
        radii = f.builder.div(f.root).size(10).bgRadial(stops).bgRadialRadii(4, uiPct(50));
    };
    f.frame();
    auto compositing = [&](PrLayoutNode node) {
        return prLayoutCompositingStyleRecord(f.tree, f.record(node).groups[PrLayoutGroup_Compositing]);
    };
    CHECK(compositing(circle).clipKind == PrLayoutClipKind_Shape);
    CHECK(compositing(circle).clipShape != kPrLayoutShapeNone);
    CHECK(compositing(circle).clipBox == PrLayoutGeometryBox_ContentBox);
    CHECK(compositing(masks[1]).mask == compositing(masks[0]).mask);
    for (uint32_t i = 2; i < 6; ++i)
        CHECK(compositing(masks[i]).mask != compositing(masks[0]).mask);
    PrLayoutGradient gradient = prLayoutBackgroundLayer(f.tree, f.decoration(radii).backgroundLayers, 0).gradient;
    CHECK(gradient.extent == PrLayoutRadialExtent_Radii);
    CHECK(prLayoutUnitToPx(prLayoutWordPxValue(gradient.radiusX.bits)) == 4);
    CHECK(prLayoutWordPercentValue(gradient.radiusY.bits) == doctest::Approx(50));
}

TEST_CASE("a text input's caret and selection take the colors of the element's style") {
    ElementFixture f;
    String value = "cat";
    PrLayoutNode field = kPrLayoutNodeNone;
    bool focus = true;
    constexpr PrColor kCaret{1, 0, 0, 1};
    constexpr PrColor kSelection{0, 1, 0, 0.5f};
    f.build = [&] {
        UiElement input = f.builder.div(f.root).w(200).h(30).caretColor(kCaret).selectionColor(kSelection);
        if (focus)
            input.takeFocus();
        field = input;
        PrStringView changed{};
        if (input.edit({.value = value}, &changed))
            value = changed;
    };
    f.frame();
    focus = false;
    f.frame();
    REQUIRE(prUiIsFocused(f.ui, field));
    PrLayoutCaret caret{};
    REQUIRE(prLayoutTreeCarets(f.tree, &caret, 1) == 1);
    CHECK(sameColor(caret.color, kCaret));
    prUiTextEditSetSelection(f.ui, field, PrUiTextSelection{0, 3});
    f.frame();
    bool highlighted = false;
    // The text is in the box that scrolls it.
    PrLayoutNode line = prLayoutNodeFirstChild(f.tree, field);
    for (PrLayoutNode at = prLayoutNodeFirstChild(f.tree, line); at != kPrLayoutNodeNone;
            at = prLayoutNodeNextSibling(f.tree, at)) {
        PrLayoutHighlight highlight{};
        if (prLayoutNodeKind(f.tree, at) == PrLayoutNodeKind_Text && prLayoutNodeHighlights(f.tree, at, &highlight, 1))
            highlighted = sameColor(highlight.background, kSelection);
    }
    CHECK(highlighted);
}

TEST_CASE("the variants of another node's states and of reduced transparency apply while they hold") {
    ElementFixture f;
    PrLayoutNode group = kPrLayoutNodeNone;
    PrLayoutNode pressed = kPrLayoutNodeNone;
    PrLayoutNode focused = kPrLayoutNodeNone;
    PrLayoutNode glass = kPrLayoutNodeNone;
    bool focus = false;
    f.build = [&] {
        UiElement g = f.builder.div(f.root).size(40).pressable().focusable();
        if (focus)
            g.takeFocus();
        group = g;
        pressed = f.builder.div(g).size(10).active(group, [](UiElement& e) { e.opacity(0.5f); });
        focused = f.builder.div(f.root).size(10).focusWithin(group, [](UiElement& e) { e.opacity(0.25f); });
        glass = f.builder.div(f.root).size(10).backdropBlur(8).transparencyReduce([](UiElement& e) {
            e.backdropBlur(0).bg(PrColor{1, 1, 1, 1});
        });
    };
    auto opacity = [&](PrLayoutNode node) {
        return prLayoutEffectStyleRecord(f.tree, f.record(node).groups[PrLayoutGroup_Effect]).opacity;
    };
    f.frame();
    CHECK(opacity(pressed) == 1);
    CHECK(sameColor(f.decoration(glass).background, PrColor{}));
    f.down(30, 30);
    f.frame();
    CHECK(opacity(pressed) == 0.5f);
    f.up(30, 30);
    focus = true;
    f.frame();
    focus = false;
    f.frame();
    CHECK(opacity(focused) == 0.25f);
    f.preferences.reducedTransparency = true;
    f.frame();
    CHECK(sameColor(f.decoration(glass).background, PrColor{1, 1, 1, 1}));
}

TEST_CASE("a spinning element is a layer that the compositor turns") {
    ElementFixture f;
    PrLayoutNode spinner = kPrLayoutNodeNone;
    f.build = [&] { spinner = f.builder.div(f.root).size(10).animateSpin(); };
    f.frame();
    CHECK(prLayoutEffectStyleRecord(f.tree, f.record(spinner).groups[PrLayoutGroup_Effect]).layer);
    CHECK(prLayoutCompositorStats(f.compositor).sampled == 1);
    // At the display's rate, the turn wants every frame.
    CHECK(prUiOutput(f.ui).wantsFrame);
}

TEST_CASE("an element animating in is a layer that the compositor moves from away, and plain once it ends") {
    ElementFixture f;
    PrClockTime start{};
    bool started = false;
    PrLayoutNode e = kPrLayoutNodeNone;
    f.build = [&] {
        if (!started)
            start = f.builder.time();
        started = true;
        UiAnimation animation{.start = start, .duration = 150, .ease = UiEase_Out};
        e = f.builder.div(f.root).size(10).animateIn(animation, UiAway{.opacity = 0, .translateY = -4}).node();
    };
    auto layer = [&] { return prLayoutEffectStyleRecord(f.tree, f.record(e).groups[PrLayoutGroup_Effect]).layer; };
    f.frame();
    CHECK(layer());
    // It fades and moves, each a track of its own.
    CHECK(prLayoutCompositorStats(f.compositor).sampled == 2);
    CHECK(prUiOutput(f.ui).wantsFrame);
    f.frame(200);
    CHECK_FALSE(layer());
    CHECK(prLayoutCompositorStats(f.compositor).sampled == 0);
}

TEST_CASE("a memo that animates in is kept while the compositor plays the animation") {
    ElementFixture f;
    uint32_t builds = 0;
    PrClockTime start{};
    bool started = false;
    f.build = [&] {
        if (!started)
            start = prUiCurrentRound(f.ui)->time;
        started = true;
        struct Memo {
            PrClockTime start;
            uint32_t* builds;
            bool operator==(const Memo&) const = default;

            void build(UiBuilder& ui, UiElement root) const {
                ++*builds;
                ui.div(root).size(10).animateIn(UiAnimation{.start = start, .duration = 150}, UiAway{.opacity = 0});
            }
        };
        f.builder.memo(f.root, Memo{.start = start, .builds = &builds});
    };
    f.frame();
    f.frame(50);
    CHECK(builds == 1);
    CHECK(prLayoutCompositorStats(f.compositor).sampled == 1);
    CHECK(prUiOutput(f.ui).wantsFrame);
    f.frame(50);
    CHECK(builds == 1);
}

TEST_CASE("an element animating out holds where it is away once the animation ends") {
    ElementFixture f;
    PrClockTime start{};
    bool started = false;
    f.build = [&] {
        if (!started)
            start = f.builder.time();
        started = true;
        UiAnimation animation{.start = start, .duration = 150};
        f.builder.div(f.root).size(10).animateOut(animation, UiAway{.scale = 0.95f, .translateY = uiPct(100)});
    };
    f.frame();
    f.frame(200);
    CHECK(prLayoutCompositorStats(f.compositor).sampled == 1);
}

TEST_CASE("a memo that spins at a frame rate keeps its animation, and wants frames only at its ticks") {
    ElementFixture f;
    Builds builds;
    f.build = [&] { f.builder.memo(f.root, TestSpinner{.builds = &builds}); };
    f.frame(10);
    f.frame(10);
    uint32_t built = builds.spinners;
    // Between ticks of four a second, the context wants no frame until the next tick.
    PrAppOutput output = prUiOutput(f.ui);
    CHECK_FALSE(output.wantsFrame);
    CHECK(output.frameTime == prUiTimelineOrigin(f.ui) + 250);
    // The frame at the tick keeps the memo, whose track the compositor still samples.
    f.frame(240);
    CHECK(builds.spinners == built);
    CHECK(prLayoutCompositorStats(f.compositor).sampled == 1);
    CHECK(prUiOutput(f.ui).frameTime == prUiTimelineOrigin(f.ui) + 500);
}

TEST_CASE("a clamped block shows its first lines, the last ending in an ellipsis") {
    TextFixture f;
    PrLayoutNode clamped = kPrLayoutNodeNone;
    f.build = [&] {
        clamped = f.builder.div(f.root).w(40).leading(10).lineClamp(2).text("a long line of text that wraps often");
    };
    f.frame();
    CHECK(f.bounds(clamped).bottom - f.bounds(clamped).top == 20);
}

TEST_CASE("text that hyphenates nowhere keeps a soft hyphen's word whole") {
    TextFixture f;
    PrLayoutNode word = kPrLayoutNodeNone;
    f.build = [&] { word = f.builder.div(f.root).w(20).leading(10).hyphensNone().text("hy­phen"); };
    f.frame();
    CHECK(f.bounds(word).bottom - f.bounds(word).top == 10);
}

TEST_CASE("each call of text-wrap sets how lines wrap and how they break, as CSS's shorthand does") {
    ElementFixture f;
    PrLayoutNode wrapped = kPrLayoutNodeNone;
    PrLayoutNode pretty = kPrLayoutNodeNone;
    f.build = [&] {
        wrapped = f.builder.div(f.root).textBalance().textWrap().text("wrapped");
        pretty = f.builder.div(f.root).textNowrap().textPretty().text("pretty");
    };
    f.frame();
    PrLayoutFontStyle font = prLayoutFontStyleRecord(f.tree, f.record(wrapped).groups[PrLayoutGroup_Font]);
    CHECK(font.textWrapMode == PrLayoutTextWrapMode_Wrap);
    CHECK(font.textWrapStyle == PrLayoutTextWrapStyle_Auto);
    font = prLayoutFontStyleRecord(f.tree, f.record(pretty).groups[PrLayoutGroup_Font]);
    CHECK(font.textWrapMode == PrLayoutTextWrapMode_Wrap);
    CHECK(font.textWrapStyle == PrLayoutTextWrapStyle_Pretty);
}

TEST_CASE("balanced text breaks into as many lines of nearer equal length") {
    TextFixture f;
    PrLayoutNode greedy = kPrLayoutNodeNone;
    PrLayoutNode balanced = kPrLayoutNodeNone;
    f.build = [&] {
        UiElement column = f.builder.div(f.root).w(200);
        greedy = f.builder.div(column).text("one two three four five six seven");
        balanced = f.builder.div(column).textBalance().text("one two three four five six seven");
    };
    f.frame();
    // The widths of each line's text, in order.
    auto lines = [&](PrLayoutNode element, PrLayoutRect* out) {
        PrLayoutNode text = prLayoutNodeLastChild(f.tree, element);
        return prLayoutNodeTextRangeBoxes(f.tree, text, 0, 33, PrLayoutCoordinates_Viewport, out, 4);
    };
    PrLayoutRect greedyLines[4] = {};
    PrLayoutRect balancedLines[4] = {};
    REQUIRE(lines(greedy, greedyLines) == 2);
    REQUIRE(lines(balanced, balancedLines) == 2);
    auto spread = [](const PrLayoutRect* line) {
        return prF32Abs(width(prLayoutRectToPx(line[0])) - width(prLayoutRectToPx(line[1])));
    };
    CHECK(spread(balancedLines) < spread(greedyLines));
}

// Properties that the builder accepts while layout does not yet apply them. Each states what it does once layout does.

TEST_CASE("children of an element that preserves 3D share its space under its parent's perspective" * doctest::skip()) {
    ElementFixture f;
    PrLayoutNode flat = kPrLayoutNodeNone;
    PrLayoutNode preserved = kPrLayoutNodeNone;
    f.build = [&] {
        UiElement stage = f.builder.div(f.root).perspective(100);
        UiElement a = f.builder.div(stage).size(10).rotateY(45);
        flat = f.builder.div(a).size(10).translateZ(50);
        UiElement b = f.builder.div(stage).size(10).rotateY(45).transform3d();
        preserved = f.builder.div(b).size(10).translateZ(50);
    };
    f.frame();
    CHECK(f.bounds(flat).left != f.bounds(preserved).left);
}

TEST_CASE("a text shadow draws under the element's text" * doctest::skip()) {
    ElementFixture f;
    PrLayoutNode shadowed = kPrLayoutNodeNone;
    f.build = [&] { shadowed = f.builder.span(f.root).textShadowMd().text("shadow"); };
    f.frame();
    CHECK(f.decoration(shadowed).shadows != 0);
}

TEST_CASE("a scroll container that snaps stops a scroll at a child's start" * doctest::skip()) {
    ElementFixture f;
    PrLayoutNode scroller = kPrLayoutNodeNone;
    f.build = [&] {
        UiElement s = f.builder.div(f.root).w(100).h(50).overflowYScroll().snapY(PrUiSnapStrictness_Mandatory);
        scroller = s;
        for (uint32_t i = 0; i < 4; ++i)
            f.builder.div(s, i).h(50).snapStart();
    };
    f.frame();
    prUiScrollTo(f.ui, scroller, prLayoutScrollVecFromPx(PrDVec2{0, 30}), PrUiScrollBehavior_Instant);
    f.frame();
    CHECK(prLayoutScrollVecToPxFloat(prLayoutNodeScroll(f.tree, scroller)).y == 50);
}

TEST_CASE("a line that is longer than its text input stays within it, and scrolls to the caret and back") {
    TextFixture f;
    PrLayoutNode field = kPrLayoutNodeNone;
    f.build = [&] {
        UiElement input = f.builder.div(f.root).flex().w(100).h(30).px(8).takeFocus();
        field = input;
        PrStringView changed{};
        input.edit({.value = "/a/path/that/is/much/longer/than/its/input/is/wide"}, &changed);
    };
    f.frame();
    PrLayoutNode line = prLayoutNodeFirstChild(f.tree, field);
    auto bounds = [&](PrLayoutNode node) {
        return prLayoutRectToPx(prLayoutNodeBounds(f.tree, node, PrLayoutCoordinates_Viewport));
    };
    CHECK(width(bounds(line)) == doctest::Approx(84));
    CHECK(width(bounds(prLayoutNodeFirstChild(f.tree, line))) > 200);
    auto caretAt = [&](PrAppKey key) {
        f.key(key);
        f.frame();
        f.frame();
        f.frame();
        PrLayoutRect rect{};
        uint32_t at = uint32_t(prUiTextEditSelection(f.ui, field).caret);
        PrTextAffinity affinity = PrTextAffinity_Downstream;
        REQUIRE(prLayoutNodeTextCaret(f.tree, prLayoutNodeFirstChild(f.tree, line), at, affinity,
            PrLayoutCoordinates_Viewport, &rect));
        return prLayoutRectToPx(rect).left;
    };
    PrRect port = bounds(line);
    // The caret at the end has room to show.
    float end = caretAt(PrAppKey_End);
    CHECK(end > port.left);
    CHECK(end <= port.right - 1);
    CHECK(caretAt(PrAppKey_Home) == doctest::Approx(port.left));
}
