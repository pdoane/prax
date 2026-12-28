#include "pr/array.h"
#include "pr/function.h"
#include "pr/layout_query.h"
#include "pr/layout_tree.h"
#include "pr/ui_element.h"
#include "pr/ui_virtual_list.h"

#include "tools/harness/ui_fixture.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

// An item that a round created, and where the list placed it.
struct Created {
    uint32_t item;
    PrUiKey key;
    PrLayoutNode node;
    double start;
};

// A list of items of several sizes in a scroll container 200 by 300 px, along Y, or along X from the right in
// vertical-rl text. Each item's size is its model's, and the list estimates 25 px for each. With a header, the items
// lie in a body between a header 40 px long, which sticks at the scrollport's start, behind as much scroll padding, and
// a footer 30 px long.
struct Scene {
    static constexpr float kHeader = 40;
    static constexpr float kFooter = 30;
    UiFixture f;
    UiBuilder builder{{.ui = f.ui}};
    Array<float> sizes;
    Array<PrUiKey> keys;
    PrUiKey nextKey = 1;
    bool vertical = false;
    bool header = false;
    bool follows = false;
    bool keeps = false;                    // the container's subtree is kept while nothing that it read changed
    float overscan = 0;                    // the px past the scrollport whose items the list creates too
    uint32_t builds = 0;                   // the rounds that built the container's subtree
    PrLayoutNode container = kPrLayoutNodeNone;
    PrUiVirtualList* list = nullptr;       // the list of the last round
    PrUiVirtualListWindow window{};
    Array<Created> created;                // the items that the last round created, in order
    double length = 0;                     // the length of the whole list in the last round
    Function<void(PrUiVirtualList*)> once; // runs in the next round's build, before the window
    Function<bool(uint32_t)> disabled;     // whether an item is disabled, or none for none

    explicit Scene(uint32_t count) {
        for (uint32_t i = 0; i < count; ++i)
            add(i, 20 + float(i % 4) * 10);
        f.build = [this] { build(); };
    }

    void add(uint32_t at, float size) {
        sizes.insert(at, size);
        keys.insert(at, nextKey++);
    }

    PrLayoutStyleIndex containerStyle() {
        PrLayoutBoxStyle box = prLayoutBoxStyleDefault();
        box.display = PrLayoutDisplay_Block;
        box.position = PrLayoutPosition_Absolute;
        box.width = prLayoutLengthPx(200);
        box.height = prLayoutLengthPx(300);
        box.overflowX = vertical ? PrLayoutOverflow_Auto : PrLayoutOverflow_Hidden;
        box.overflowY = vertical ? PrLayoutOverflow_Hidden : PrLayoutOverflow_Auto;
        PrLayoutScrollStyle scroll = prLayoutScrollStyleDefault();
        if (header)
            scroll.padding[vertical ? PrRectSide_Right : PrRectSide_Top] = prLayoutLengthPx(kHeader);
        PrLayoutFontStyle font = prLayoutFontStyleDefault();
        font.writingMode = vertical ? PrLayoutWritingMode_VerticalRl : PrLayoutWritingMode_HorizontalTb;
        PrLayoutStyle record = prLayoutStyleDefault();
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
        record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(f.tree, &font);
        record.groups[PrLayoutGroup_Scroll] = prLayoutScrollStyleIntern(f.tree, &scroll);
        return prLayoutStyleIntern(f.tree, &record);
    }

    void build() {
        container = prUiElement(f.ui, f.root, 0, containerStyle(), PrUiFlag_Scrollable);
        if (keeps && prUiKeep(f.ui, container))
            return;
        ++builds;
        if (keeps)
            prUiTrackBegin(f.ui, container, nullptr, nullptr);
        PrLayoutNode body = kPrLayoutNodeNone;
        if (header) {
            UiElement top = builder.div(container, 1).sticky().bg(PrColor{1, 0, 0, 1});
            if (vertical)
                top.w(kHeader).right(0);
            else
                top.h(kHeader).top(0);
            body = builder.div(container, 2);
        }
        PrUiVirtualListDesc desc{
            .container = container,
            .parent = body,
            .axis = PrUiAxisFlags(vertical ? PrUiAxisFlag_X : PrUiAxisFlag_Y),
            .reversed = vertical,
            .size = 25,
            .overscan = overscan,
            .keys = true,
            .followsEnd = follows,
        };
        list = prUiVirtualList(f.ui, &desc);
        if (once) {
            once(list);
            once.reset();
        }
        window = prUiVirtualListWindow(f.ui, list, sizes.count());
        created.clear();
        if (window.held < window.first)
            item(window.held);
        for (uint32_t i = window.first; i < window.end; ++i)
            item(i);
        if (window.held != kPrUiVirtualListNone && window.held >= window.end)
            item(window.held);
        if (header) {
            UiElement bottom = builder.div(container, 3);
            if (vertical)
                bottom.w(kFooter);
            else
                bottom.h(kFooter);
        }
        length = prLayoutVirtualListLength(prUiVirtualListSizes(list));
        if (keeps)
            prUiTrackEnd(f.ui, container);
    }

    void item(uint32_t i) {
        PrLayoutNode node = prUiVirtualListItem(builder.handle(), list, i, keys[i]);
        float size = sizes[i];
        UiElement(&builder, node).w(vertical ? size : 200).h(vertical ? 300 : size).focusable()
            .disabled(disabled && disabled(i));
        double start = prLayoutVirtualListStart(prUiVirtualListSizes(list), i);
        created.push(Created{.item = i, .key = keys[i], .node = node, .start = start});
    }

    // The room before the items and after them.
    double before() const { return header ? double(kHeader) : 0; }
    double after() const { return header ? double(kFooter) : 0; }

    // The container's offset along the list, in px from its start.
    double offset() {
        PrDVec2 px = prLayoutScrollVecToPx(prLayoutNodeScroll(f.tree, container));
        return vertical ? -px.x : px.y;
    }

    void scrollTo(double offset) {
        PrDVec2 px = vertical ? PrDVec2{-offset, 0} : PrDVec2{0, offset};
        prUiScrollTo(f.ui, container, prLayoutScrollVecFromPx(px), PrUiScrollBehavior_Instant);
    }

    // The span of `node` along the list as painted, in px from the scrollport's start.
    void span(PrLayoutNode node, double* start, double* size) {
        PrRect box = prLayoutRectToPx(prLayoutNodeBounds(f.tree, node, PrLayoutCoordinates_Viewport));
        *size = double(vertical ? box.right - box.left : box.bottom - box.top);
        *start = double(vertical ? 200 - box.right : box.top);
    }

    // Returns how far the end of the last item is from the end of the scrollport, in px, if the round created it.
    double beforeEnd() {
        const Created* last = find(keys[keys.count() - 1]);
        REQUIRE(last != nullptr);
        double start = 0;
        double size = 0;
        span(last->node, &start, &size);
        return (vertical ? 200 : 300) - (start + size);
    }

    const Created* find(PrUiKey key) const {
        for (const Created& c : created) {
            if (c.key == key)
                return &c;
        }
        return nullptr;
    }

    // Checks that each item that the round created in the window shows at its place in the whole list, at its size,
    // that the window covers the scrollport, and that the container scrolls over the whole list and the room around it.
    void checkPlaced() {
        double at = offset();
        double end = 0;
        bool first = true;
        for (const Created& c : created) {
            if (c.item == window.held)
                continue;
            double start = 0;
            double size = 0;
            span(c.node, &start, &size);
            CHECK(size == sizes[c.item]);
            CHECK(start == doctest::Approx(before() + c.start - at));
            if (first)
                CHECK(start <= (at < before() ? before() - at : 0));
            first = false;
            end = start + size;
        }
        // The items cover the scrollport, but for the footer after the last.
        double port = vertical ? 200 : 300;
        CHECK(end + (window.end == sizes.count() ? after() : 0) >= port);
        PrLayoutScrollInfo info{};
        REQUIRE(prLayoutNodeScrollInfo(f.tree, container, &info));
        PrDVec2 range = prLayoutScrollVecToPx(PrLayoutScrollVec{info.range.left, info.range.bottom});
        CHECK((vertical ? -range.x : range.y) == doctest::Approx(before() + length + after() - port));
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a virtual list creates the items around its scrollport, each at its place in the whole list") {
    for (uint32_t mode = 0; mode < 4; ++mode) {
        bool vertical = (mode & 1) != 0;
        bool header = (mode & 2) != 0;
        CAPTURE(vertical);
        CAPTURE(header);
        Scene s(1000);
        s.vertical = vertical;
        s.header = header;
        CHECK(s.f.frame() < 4);
        CHECK(s.window.first == 0);
        CHECK(s.created.count() < 20);
        s.checkPlaced();
        // A scroll far into the list creates the items there, and the list learns their sizes without moving what shows
        // at the scrollport's start.
        s.scrollTo(15000);
        CHECK(s.f.frame() < 4);
        CHECK(s.window.first > 400);
        CHECK(s.created.count() < 20);
        s.checkPlaced();
    }
}

TEST_CASE("the item at a virtual list's scrollport stays put as items come and go before it") {
    Scene s(1000);
    s.f.frame();
    s.scrollTo(15000);
    s.f.frame();
    const Created* top = &s.created[1];
    PrUiKey key = top->key;
    double start = 0;
    double size = 0;
    s.span(top->node, &start, &size);
    s.once = [&](PrUiVirtualList* list) {
        for (uint32_t i = 0; i < 50; ++i)
            s.add(0, 40);
        prUiVirtualListSplice(list, 0, 0, 50);
        s.sizes.erase(100);
        s.keys.erase(100);
        prUiVirtualListSplice(list, 100, 1, 0);
    };
    s.f.frame();
    top = s.find(key);
    REQUIRE(top != nullptr);
    double moved = 0;
    s.span(top->node, &moved, &size);
    CHECK(moved == doctest::Approx(start));
    s.checkPlaced();
}

TEST_CASE("a virtual list reveals an item by the least scroll that shows it") {
    Scene s(1000);
    s.f.frame();
    auto reveal = [&](uint32_t item) -> PrLayoutNode {
        s.once = [&s, item](PrUiVirtualList* list) { prUiVirtualListReveal(s.f.ui, list, item); };
        s.f.frame();
        for (const Created& c : s.created) {
            if (c.item == item)
                return c.node;
        }
        return kPrLayoutNodeNone;
    };
    // From before it, the item comes to the scrollport's end, and from after it, to its start.
    PrLayoutNode slot = reveal(500);
    REQUIRE(slot != kPrLayoutNodeNone);
    double start = 0;
    double size = 0;
    s.span(slot, &start, &size);
    CHECK(start + size == doctest::Approx(300));
    slot = reveal(10);
    REQUIRE(slot != kPrLayoutNodeNone);
    s.span(slot, &start, &size);
    CHECK(start == doctest::Approx(0));
    s.checkPlaced();
}

TEST_CASE("a virtual list's items lie between what comes before and after them, and reveal below a header") {
    for (uint32_t mode = 0; mode < 2; ++mode) {
        bool vertical = mode != 0;
        CAPTURE(vertical);
        Scene s(1000);
        s.vertical = vertical;
        s.header = true;
        s.f.frame();
        s.f.frame();
        // The list starts at the start of the content, with the header before its first item.
        CHECK(s.offset() == 0);
        double start = 0;
        double size = 0;
        s.span(s.created[0].node, &start, &size);
        CHECK(start == Scene::kHeader);
        s.checkPlaced();

        // From after it, an item comes to the end of the header, which sticks, and from before it, to the scrollport's
        // end.
        auto reveal = [&](uint32_t item) {
            s.once = [&s, item](PrUiVirtualList* list) { prUiVirtualListReveal(s.f.ui, list, item); };
            s.f.frame();
            for (const Created& c : s.created) {
                if (c.item == item)
                    return c.node;
            }
            return PrLayoutNode(kPrLayoutNodeNone);
        };
        PrLayoutNode node = reveal(500);
        REQUIRE(node != kPrLayoutNodeNone);
        s.span(node, &start, &size);
        CHECK(start + size == doctest::Approx(vertical ? 200 : 300));
        node = reveal(10);
        REQUIRE(node != kPrLayoutNodeNone);
        s.span(node, &start, &size);
        CHECK(start == doctest::Approx(Scene::kHeader));
        node = reveal(0);
        CHECK(s.offset() == 0);
        s.checkPlaced();

        // At the end, the footer follows the last item, once the list learns the sizes there.
        s.scrollTo(1e9);
        s.f.frame();
        s.scrollTo(1e9);
        s.f.frame();
        s.checkPlaced();
        CHECK(s.created[s.created.count() - 1].item == 999);
    }
}

TEST_CASE("an item that holds focus stays created while it is scrolled away, and takes no room") {
    Scene s(1000);
    s.f.frame();
    PrUiKey key = s.keys[2];
    double start = 0;
    double size = 0;
    s.span(s.find(key)->node, &start, &size);
    s.f.press(100, float(start) + 5);
    s.f.frame();
    CHECK(prUiIsFocused(s.f.ui, s.find(key)->node));

    s.scrollTo(15000);
    s.f.frame();
    CHECK(s.window.held == 2);
    CHECK(s.created[0].item == 2);
    CHECK(prUiIsFocused(s.f.ui, s.find(key)->node));
    PrLayoutNode holder = prLayoutNodeParent(s.f.tree, s.find(key)->node);
    s.span(holder, &start, &size);
    CHECK(size == 0);
    s.checkPlaced();

    // Back in the window, the item takes its room again, at its size.
    s.scrollTo(0);
    s.f.frame();
    CHECK(s.window.held == kPrUiVirtualListNone);
    CHECK(prUiIsFocused(s.f.ui, s.find(key)->node));
    s.checkPlaced();

    // Once focus moves to another item, the list holds that one instead.
    s.f.press(100, 295);
    s.f.frame();
    CHECK_FALSE(prUiIsFocused(s.f.ui, s.find(key)->node));
    uint32_t focused = kPrUiVirtualListNone;
    for (const Created& c : s.created) {
        if (prUiIsFocused(s.f.ui, c.node))
            focused = c.item;
    }
    REQUIRE(focused != kPrUiVirtualListNone);
    s.scrollTo(15000);
    s.f.frame();
    CHECK(s.window.held == focused);
    CHECK(s.find(key) == nullptr);
}

TEST_CASE("a virtual list that follows its end opens there, and stays there as items arrive, until a scroll leaves") {
    Scene s(1000);
    s.follows = true;
    s.f.frame();
    CHECK(s.beforeEnd() == doctest::Approx(0));
    CHECK(prUiVirtualListAtEnd(s.list));
    s.checkPlaced();

    // An item arrives, and grows, as a message streams in.
    s.add(s.sizes.count(), 30);
    s.f.frame();
    CHECK(s.beforeEnd() == doctest::Approx(0));
    for (uint32_t line = 0; line < 20; ++line) {
        s.sizes[s.sizes.count() - 1] += 20;
        s.f.frame();
        CHECK(s.beforeEnd() == doctest::Approx(0));
    }
    s.checkPlaced();

    // Away from the end, what the list shows holds still as items arrive.
    s.scrollTo(s.offset() - 100);
    s.f.frame();
    CHECK_FALSE(prUiVirtualListAtEnd(s.list));
    PrUiKey held = s.created[0].key;
    double start = 0;
    double size = 0;
    s.span(s.find(held)->node, &start, &size);
    s.add(s.sizes.count(), 60);
    s.f.frame();
    double now = 0;
    s.span(s.find(held)->node, &now, &size);
    CHECK(now == doctest::Approx(start));

    // A scroll back to the end follows it again.
    s.scrollTo(1e9);
    s.f.frame();
    CHECK(prUiVirtualListAtEnd(s.list));
    s.add(s.sizes.count(), 40);
    s.f.frame();
    CHECK(s.beforeEnd() == doctest::Approx(0));

    // So does the program's scroll to the end, in the round that an item arrives.
    s.scrollTo(0);
    s.f.frame();
    s.once = [&s](PrUiVirtualList* list) { prUiVirtualListScrollToEnd(s.f.ui, list); };
    s.add(s.sizes.count(), 50);
    s.f.frame();
    CHECK(s.beforeEnd() == doctest::Approx(0));
    s.add(s.sizes.count(), 50);
    s.f.frame();
    CHECK(s.beforeEnd() == doctest::Approx(0));
    s.checkPlaced();
}

TEST_CASE("a short virtual list that follows its end starts at its start") {
    Scene s(3);
    s.follows = true;
    s.f.frame();
    CHECK(s.offset() == 0);
    double start = 0;
    double size = 0;
    s.span(s.created[0].node, &start, &size);
    CHECK(start == 0);
}

TEST_CASE("a virtual list's keys move focus among its items by their indices, to items that it has not created") {
    for (uint32_t mode = 0; mode < 2; ++mode) {
        bool vertical = mode != 0;
        CAPTURE(vertical);
        Scene s(1000);
        s.vertical = vertical;
        s.f.frame();
        // The item that has focus, which the round created and the scrollport shows.
        auto focused = [&]() -> uint32_t {
            for (const Created& c : s.created) {
                if (!prUiIsFocused(s.f.ui, c.node))
                    continue;
                double start = 0;
                double size = 0;
                s.span(c.node, &start, &size);
                CHECK(start >= -0.5);
                CHECK(start + size <= (vertical ? 200 : 300) + 0.5);
                return c.item;
            }
            return kPrUiVirtualListNone;
        };
        double start = 0;
        double size = 0;
        s.span(s.find(s.keys[1])->node, &start, &size);
        s.f.press(vertical ? 200 - float(start) - 5 : 100, vertical ? 100 : float(start) + 5);
        s.f.frame();
        REQUIRE(focused() == 1);
        // Along the axis toward its end, the next item, which is to the left in vertical-rl text.
        s.f.key(vertical ? PrAppKey_Left : PrAppKey_Down);
        s.f.frame();
        CHECK(focused() == 2);
        s.f.key(PrAppKey_End);
        s.f.frame();
        CHECK(focused() == 999);
        s.f.key(PrAppKey_PageUp);
        s.f.frame();
        uint32_t paged = focused();
        CHECK(paged < 999);
        CHECK(paged > 980);
        s.f.key(vertical ? PrAppKey_Right : PrAppKey_Up);
        s.f.frame();
        CHECK(focused() == paged - 1);
        s.f.key(PrAppKey_Home);
        s.f.frame();
        CHECK(focused() == 0);
        // The program moves focus as the keys do, to an item that the list has not created.
        s.once = [&s](PrUiVirtualList* list) { prUiVirtualListFocus(s.f.ui, list, 500); };
        s.f.frame();
        CHECK(focused() == 500);
        s.checkPlaced();
    }
}

TEST_CASE("a virtual list moves focus to an item in its first round, before its window counts the item") {
    Scene s(1000);
    s.once = [&s](PrUiVirtualList* list) { prUiVirtualListFocus(s.f.ui, list, 500); };
    s.f.frame();
    const Created* item = s.find(s.keys[500]);
    REQUIRE(item != nullptr);
    CHECK(prUiIsFocused(s.f.ui, item->node));
    double start = 0;
    double size = 0;
    s.span(item->node, &start, &size);
    CHECK(start >= -0.5);
    CHECK(start + size <= 300.5);
    s.checkPlaced();
}

TEST_CASE("a virtual list's keys pass over the items that are disabled, to items that it has not created as well") {
    Scene s(1000);
    s.disabled = [](uint32_t i) { return i == 0 || i == 2 || i == 3 || i >= 997; };
    s.f.frame();
    // The item that has focus, which the round created.
    auto focused = [&]() -> uint32_t {
        for (const Created& c : s.created) {
            if (prUiIsFocused(s.f.ui, c.node))
                return c.item;
        }
        return kPrUiVirtualListNone;
    };
    s.once = [&s](PrUiVirtualList* list) { prUiVirtualListFocus(s.f.ui, list, 1); };
    s.f.frame();
    REQUIRE(focused() == 1);
    s.f.key(PrAppKey_Down);
    s.f.frame();
    CHECK(focused() == 4);
    s.f.key(PrAppKey_Up);
    s.f.frame();
    CHECK(focused() == 1);
    // Past the first item that takes focus, focus stays where it is.
    s.f.key(PrAppKey_Up);
    s.f.frame();
    CHECK(focused() == 1);
    s.f.key(PrAppKey_End);
    s.f.frame();
    CHECK(focused() == 996);
    s.f.key(PrAppKey_Down);
    s.f.frame();
    CHECK(focused() == 996);
    s.checkPlaced();
    s.f.key(PrAppKey_Home);
    s.f.frame();
    CHECK(focused() == 1);
    s.checkPlaced();
}

TEST_CASE("a scroll to the end of a virtual list's range shows its end, as the list learns the sizes there") {
    // The items are 35 px on average, past their estimate of 25 px.
    Scene s(1000);
    s.f.frame();
    s.scrollTo(1e9);
    s.f.frame();
    const Created& last = s.created[s.created.count() - 1];
    REQUIRE(last.item == 999);
    double start = 0;
    double size = 0;
    s.span(last.node, &start, &size);
    CHECK(start + size == doctest::Approx(300));
    s.checkPlaced();
}

TEST_CASE("a kept virtual list is kept as a scroll moves within the items that it created, and built again past them") {
    Scene s(1000);
    s.keeps = true;
    s.overscan = 100;
    s.f.frame();
    s.f.move(100, 150);
    s.f.frame();
    uint32_t builds = s.builds;
    PrUiVirtualListWindow window = s.window;
    s.f.wheel(100, 150, 0, 10);
    s.f.frame();
    CHECK(s.offset() == doctest::Approx(10));
    CHECK(s.builds == builds);
    // A scroll that no input routed, as the compositor's own, moves past the items that the list created, with the
    // pointer away, so that no hover changes.
    s.f.move(300, 350);
    s.f.frame();
    builds = s.builds;
    prLayoutNodeSetScroll(s.f.tree, s.container, prLayoutScrollVecFromPx(PrDVec2{0, 3000}));
    s.f.frame();
    CHECK(s.builds > builds);
    CHECK(s.window.first > window.end);
    s.checkPlaced();
}
