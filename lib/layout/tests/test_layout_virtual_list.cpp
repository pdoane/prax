#include "pr/array.h"
#include "pr/layout_virtual_list.h"

#include "tools/harness/test.h"

using namespace harness;
using namespace pr;

namespace pr_impl {

namespace {

// A list whose items are estimated at 10px, with the items that it estimated counted.
struct Fixture {
    PrLayoutVirtualList* list;
    uint32_t estimates = 0;

    Fixture() {
        list = prLayoutVirtualListCreate([](void* PR_NULLABLE context, uint32_t) {
            ++static_cast<Fixture*>(context)->estimates;
            return 10.0f;
        }, this);
    }
    ~Fixture() { prLayoutVirtualListDestroy(list); }
    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;
};

// Checks that the list holds the sizes of `model`, and that its starts are their sums.
void checkSizes(PrLayoutVirtualList* list, const Array<float>& model) {
    REQUIRE(prLayoutVirtualListCount(list) == model.count());
    double start = 0;
    for (uint32_t i = 0; i < model.count(); ++i) {
        if (i % 97 == 0 || i + 1 == model.count()) {
            CHECK(prLayoutVirtualListStart(list, i) == doctest::Approx(start));
            CHECK(prLayoutVirtualListItemSize(list, i) == model[i]);
        }
        start += double(model[i]);
    }
    CHECK(prLayoutVirtualListLength(list) == doctest::Approx(start));
    CHECK(prLayoutVirtualListStart(list, model.count()) == doctest::Approx(start));
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a virtual list adds up the sizes of its items, and finds the item at an offset") {
    Fixture f;
    CHECK(prLayoutVirtualListCount(f.list) == 0);
    CHECK(prLayoutVirtualListItemAt(f.list, 50) == 0);
    CHECK(prLayoutVirtualListOffset(f.list) == 0);
    prLayoutVirtualListReset(f.list, 2000);
    CHECK(f.estimates == 2000);
    CHECK(prLayoutVirtualListLength(f.list) == 20000);
    CHECK(prLayoutVirtualListStart(f.list, 1000) == 10000);
    CHECK(prLayoutVirtualListItemAt(f.list, 10005) == 1000);
    CHECK(prLayoutVirtualListItemAt(f.list, 10010) == 1001);
    CHECK(prLayoutVirtualListItemAt(f.list, -5) == 0);
    CHECK(prLayoutVirtualListItemAt(f.list, 1e9) == 1999);
    // A size that a layout measured changes the starts after it.
    CHECK(prLayoutVirtualListSetSize(f.list, 5, 30));
    CHECK_FALSE(prLayoutVirtualListSetSize(f.list, 5, 30.005f));
    CHECK(prLayoutVirtualListStart(f.list, 1000) == doctest::Approx(10020.005));
}

TEST_CASE("a virtual list estimates the items that it gains as its latest estimate says, from its start if it had none") {
    Fixture f;
    // Items that a list of none gains leave it at its start.
    prLayoutVirtualListSplice(f.list, 0, 0, 10);
    CHECK(prLayoutVirtualListOffset(f.list) == 0);
    CHECK(prLayoutVirtualListWindow(f.list, 0).first == 0);
    float thirty = 30;
    prLayoutVirtualListSetEstimate(f.list, [](void* PR_NULLABLE context, uint32_t) {
        return *static_cast<float*>(context);
    }, &thirty);
    prLayoutVirtualListSplice(f.list, 10, 0, 2);
    CHECK(prLayoutVirtualListLength(f.list) == 160);
    CHECK(prLayoutVirtualListOffset(f.list) == 0);
    CHECK(prLayoutVirtualListItemSize(f.list, 9) == 10);
    CHECK(prLayoutVirtualListItemSize(f.list, 10) == 30);
}

TEST_CASE("a virtual list's splices keep its sizes and their sums, within a chunk and across many") {
    Fixture f;
    Array<float> model;
    prLayoutVirtualListReset(f.list, 3000);
    for (uint32_t i = 0; i < 3000; ++i) {
        // Sizes that differ, so that a size out of place shows in the sums.
        float size = float(1 + i % 7);
        model.push(10);
        if (i % 3 == 0) {
            prLayoutVirtualListSetSize(f.list, i, size);
            model[i] = size;
        }
    }
    checkSizes(f.list, model);
    struct Splice {
        uint32_t at;
        uint32_t removed;
        uint32_t added;
    };
    // Small and large, at the start, in the middle, at chunk edges and at the end, and to nothing and back.
    const Splice splices[] = {
        {0, 1, 2}, {255, 3, 0}, {256, 0, 1}, {1000, 0, 700}, {1500, 900, 4}, {0, 0, 3000}, {10, 4000, 10},
    };
    for (const Splice& s : splices) {
        uint32_t at = s.at < model.count() ? s.at : model.count();
        uint32_t removed = s.removed < model.count() - at ? s.removed : model.count() - at;
        prLayoutVirtualListSplice(f.list, at, removed, s.added);
        model.erase(at, removed);
        for (uint32_t k = 0; k < s.added; ++k)
            model.insert(at, 10);
        checkSizes(f.list, model);
    }
    prLayoutVirtualListSplice(f.list, 0, model.count(), 0);
    model.clear();
    checkSizes(f.list, model);
    CHECK(prLayoutVirtualListItemAt(f.list, 3) == 0);
    prLayoutVirtualListSplice(f.list, 0, 0, 5);
    for (uint32_t k = 0; k < 5; ++k)
        model.push(10);
    checkSizes(f.list, model);
}

TEST_CASE("a virtual list's scroll position holds its item as the sizes and items before it change") {
    Fixture f;
    prLayoutVirtualListReset(f.list, 1000);
    prLayoutVirtualListSetPort(f.list, PrLayoutVirtualListPort{.size = 100});
    prLayoutVirtualListScrollTo(f.list, 5004);
    CHECK(prLayoutVirtualListOffset(f.list) == 5004);
    // Item 500 starts the scrollport 4px in, however far it is from the start.
    prLayoutVirtualListSetSize(f.list, 3, 60);
    CHECK(prLayoutVirtualListOffset(f.list) == 5054);
    prLayoutVirtualListSplice(f.list, 10, 0, 2);
    CHECK(prLayoutVirtualListOffset(f.list) == 5074);
    // Items after it move nothing.
    prLayoutVirtualListSplice(f.list, 600, 5, 0);
    CHECK(prLayoutVirtualListOffset(f.list) == 5074);
    // Its own item removed, it moves to where the splice was, as far into it.
    prLayoutVirtualListSplice(f.list, 500, 3, 1);
    CHECK(prLayoutVirtualListItemAt(f.list, prLayoutVirtualListOffset(f.list)) == 500);
    CHECK(prLayoutVirtualListOffset(f.list) == 5054);
    // Its item gone with every item after it, it stays at the last, and a scroll brings it back within the range.
    prLayoutVirtualListSplice(f.list, 400, prLayoutVirtualListCount(f.list) - 400, 0);
    CHECK(prLayoutVirtualListItemAt(f.list, prLayoutVirtualListOffset(f.list)) == 399);
    prLayoutVirtualListScrollTo(f.list, prLayoutVirtualListOffset(f.list));
    CHECK(prLayoutVirtualListOffset(f.list) == prLayoutVirtualListLength(f.list) - 100);
    // A reset keeps it at its item, item 95 past the one of 60px, where the estimates place it.
    prLayoutVirtualListScrollTo(f.list, 1000);
    prLayoutVirtualListReset(f.list, 300);
    CHECK(prLayoutVirtualListOffset(f.list) == 950);
}

TEST_CASE("a virtual list scrolls within its range, and reveals a span by the least it can") {
    Fixture f;
    prLayoutVirtualListReset(f.list, 100);
    prLayoutVirtualListSetPort(f.list, PrLayoutVirtualListPort{.size = 100});
    prLayoutVirtualListScrollTo(f.list, -50);
    CHECK(prLayoutVirtualListOffset(f.list) == 0);
    prLayoutVirtualListScrollTo(f.list, 5000);
    CHECK(prLayoutVirtualListOffset(f.list) == 900);
    prLayoutVirtualListScrollTo(f.list, 400);
    // A span below the scrollport comes up to its end, and one above it down to its start.
    prLayoutVirtualListReveal(f.list, 520, 530);
    CHECK(prLayoutVirtualListOffset(f.list) == 430);
    prLayoutVirtualListReveal(f.list, 300, 310);
    CHECK(prLayoutVirtualListOffset(f.list) == 300);
    prLayoutVirtualListReveal(f.list, 350, 360);
    CHECK(prLayoutVirtualListOffset(f.list) == 300);
    // A span longer than the scrollport shows from its start, whether it starts below the scrollport or above it.
    prLayoutVirtualListReveal(f.list, 600, 800);
    CHECK(prLayoutVirtualListOffset(f.list) == 600);
    prLayoutVirtualListReveal(f.list, 550, 800);
    CHECK(prLayoutVirtualListOffset(f.list) == 550);
}

TEST_CASE("a virtual list's range takes the room before its first item and after its last") {
    Fixture f;
    prLayoutVirtualListReset(f.list, 100);
    prLayoutVirtualListSetPort(f.list, PrLayoutVirtualListPort{.size = 100, .before = 30, .after = 20});
    // A list at its least offset stays there as the room before it is learned.
    CHECK(prLayoutVirtualListOffset(f.list) == -30);
    prLayoutVirtualListSetPort(f.list, PrLayoutVirtualListPort{.size = 100, .before = 40, .after = 20});
    CHECK(prLayoutVirtualListOffset(f.list) == -40);
    prLayoutVirtualListSetPort(f.list, PrLayoutVirtualListPort{.size = 100, .before = 30, .after = 20});
    prLayoutVirtualListScrollTo(f.list, -50);
    CHECK(prLayoutVirtualListOffset(f.list) == -30);
    CHECK(prLayoutVirtualListWindow(f.list, 0).first == 0);
    prLayoutVirtualListScrollTo(f.list, 5000);
    CHECK(prLayoutVirtualListOffset(f.list) == 920);
    // The offset holds before the first item as its size is learned, and a list emptied and filled again is at its
    // least offset.
    prLayoutVirtualListScrollTo(f.list, -10);
    prLayoutVirtualListSetSize(f.list, 0, 50);
    CHECK(prLayoutVirtualListOffset(f.list) == -10);
    prLayoutVirtualListSplice(f.list, 0, 100, 0);
    prLayoutVirtualListSplice(f.list, 0, 0, 10);
    CHECK(prLayoutVirtualListOffset(f.list) == -30);
}

TEST_CASE("a virtual list's window holds the items in the scrollport and in the overscan around it") {
    Fixture f;
    prLayoutVirtualListReset(f.list, 100);
    prLayoutVirtualListSetPort(f.list, PrLayoutVirtualListPort{.size = 100});
    prLayoutVirtualListScrollTo(f.list, 405);
    PrLayoutVirtualListWindow window = prLayoutVirtualListWindow(f.list, 0);
    CHECK(window.first == 40);
    CHECK(window.end == 51);
    window = prLayoutVirtualListWindow(f.list, 100);
    CHECK(window.first == 30);
    CHECK(window.end == 61);
    prLayoutVirtualListScrollTo(f.list, 0);
    window = prLayoutVirtualListWindow(f.list, 100);
    CHECK(window.first == 0);
    CHECK(window.end == 20);
}
