#include "pr/random.h"
#include "pr/rect_pack.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// The most rectangles that a test holds at once.
constexpr uint32_t kMaxLive = 256;

// Returns true if the reservations of two rectangles, each outset by `gutter`, overlap.
bool reservationsOverlap(PrIRect a, PrIRect b, int32_t gutter) {
    return a.left - gutter < b.right + gutter && b.left - gutter < a.right + gutter &&
        a.top - gutter < b.bottom + gutter && b.top - gutter < a.bottom + gutter;
}

// Checks that a placed rectangle has its extent, lies within the packer's extent with its gutter, is aligned, and keeps
// its gutter clear of every rectangle in `live`.
void checkPlaced(const PrRectPackDesc& desc, PrIRect r, PrUVec2 extent, const PrIRect* live, uint32_t count) {
    int32_t g = int32_t(desc.gutter);
    CHECK(r.right - r.left == int32_t(extent.x));
    CHECK(r.bottom - r.top == int32_t(extent.y));
    CHECK(r.left - g >= 0);
    CHECK(r.top - g >= 0);
    CHECK(r.right + g <= int32_t(desc.extent.x));
    CHECK(r.bottom + g <= int32_t(desc.extent.y));
    CHECK((r.left - g) % int32_t(desc.alignment) == 0);
    for (uint32_t i = 0; i < count; ++i)
        CHECK_FALSE(reservationsOverlap(r, live[i], g));
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a rectangle packer keeps rectangles apart, aligned and inside its extent as they are placed and removed") {
    struct Case {
        PrRectPackShelves shelves;
        uint32_t alignment;
        uint32_t gutter;
    };
    const Case cases[] = {
        {PrRectPackShelves_Fitted, 1, 0}, {PrRectPackShelves_Fitted, 1, 1}, {PrRectPackShelves_Fitted, 2, 3},
        {PrRectPackShelves_PowerOfTwo, 4, 0}, {PrRectPackShelves_PowerOfTwo, 1, 2},
    };
    for (const Case& c : cases) {
        CAPTURE(int(c.shelves));
        CAPTURE(c.alignment);
        CAPTURE(c.gutter);
        PrRectPackDesc desc = prRectPackDescDefault(PrUVec2{256, 192});
        desc.shelves = c.shelves;
        desc.alignment = c.alignment;
        desc.gutter = c.gutter;
        desc.minShelfHeight = 8;
        PrRectPack* pack = prRectPackCreate(&desc);
        PrRandom random{.state = 7};
        PrIRect live[kMaxLive];
        uint32_t count = 0;
        uint32_t placed = 0;
        uint32_t refused = 0;
        for (uint32_t step = 0; step < 4000; ++step) {
            bool remove = count == kMaxLive || (count != 0 && prRandomU32Below(&random, 3) == 0);
            if (remove) {
                uint32_t at = prRandomU32Below(&random, count);
                prRectPackRemove(pack, live[at]);
                live[at] = live[--count];
            } else {
                PrUVec2 extent{1 + prRandomU32Below(&random, 40), 1 + prRandomU32Below(&random, 30)};
                PrIRect r{};
                if (prRectPackPlace(pack, extent, &r)) {
                    checkPlaced(desc, r, extent, live, count);
                    live[count++] = r;
                    ++placed;
                } else {
                    ++refused;
                }
            }
            PrRectPackInfo info = prRectPackInfo(pack);
            REQUIRE(info.rects == count);
            for (uint32_t i = 0; i < count; ++i)
                CHECK(live[i].bottom + int32_t(c.gutter) <= int32_t(info.height));
        }
        // The sequence both filled the extent and placed in the columns that removals freed.
        CHECK(placed > 1000);
        CHECK(refused > 0);
        while (count != 0)
            prRectPackRemove(pack, live[--count]);
        PrRectPackInfo empty = prRectPackInfo(pack);
        CHECK(empty.rects == 0);
        CHECK(empty.shelves == 0);
        CHECK(empty.height == 0);
        prRectPackDestroy(pack);
    }
}

TEST_CASE("a rectangle packer places what fits its extent and refuses the rest without a change") {
    PrRectPackDesc desc = prRectPackDescDefault(PrUVec2{64, 32});
    desc.gutter = 1;
    PrRectPack* pack = prRectPackCreate(&desc);
    PrIRect r{};
    // A rectangle that fits only without its gutter does not fit.
    CHECK_FALSE(prRectPackPlace(pack, PrUVec2{63, 10}, &r));
    CHECK_FALSE(prRectPackPlace(pack, PrUVec2{10, 31}, &r));
    REQUIRE(prRectPackPlace(pack, PrUVec2{62, 30}, &r));
    CHECK(r == PrIRect{1, 1, 63, 31});
    CHECK_FALSE(prRectPackPlace(pack, PrUVec2{1, 1}, &r));
    PrRectPackInfo full = prRectPackInfo(pack);
    CHECK(full.rects == 1);
    CHECK(full.height == 32);
    prRectPackClear(pack);
    CHECK(prRectPackInfo(pack).rects == 0);
    // A shelf takes rectangles from three quarters of its height to its height, side by side; a shorter one opens a
    // shelf below.
    PrIRect a{}, b{}, c{};
    REQUIRE(prRectPackPlace(pack, PrUVec2{10, 10}, &a));
    REQUIRE(prRectPackPlace(pack, PrUVec2{10, 8}, &b));
    REQUIRE(prRectPackPlace(pack, PrUVec2{10, 6}, &c));
    CHECK(a.top == b.top);
    CHECK(b.left == a.right + 2);
    CHECK(c.top == a.bottom + 2);
    prRectPackDestroy(pack);
}

TEST_CASE("a rectangle packer of powers of two gives a removed slot's columns to the next rectangle of its class") {
    PrRectPackDesc desc = prRectPackDescDefault(PrUVec2{64, 64});
    desc.shelves = PrRectPackShelves_PowerOfTwo;
    desc.alignment = 4;
    desc.minShelfHeight = 8;
    PrRectPack* pack = prRectPackCreate(&desc);
    PrIRect a{}, b{}, c{}, d{};
    REQUIRE(prRectPackPlace(pack, PrUVec2{5, 3}, &a));
    REQUIRE(prRectPackPlace(pack, PrUVec2{7, 3}, &b));
    REQUIRE(prRectPackPlace(pack, PrUVec2{5, 9}, &c));
    CHECK(a.top == b.top);
    CHECK(b.left == 8);
    CHECK(c.top == 8);
    CHECK(prRectPackInfo(pack).height == 8 + 16);
    prRectPackRemove(pack, a);
    REQUIRE(prRectPackPlace(pack, PrUVec2{6, 7}, &d));
    CHECK(d == PrIRect{0, 0, 6, 7});
    prRectPackDestroy(pack);
}

TEST_CASE("a rectangle packer's storage does not grow when the same operations repeat") {
    PrRectPackDesc desc = prRectPackDescDefault(PrUVec2{512, 512});
    desc.gutter = 1;
    PrRectPack* pack = prRectPackCreate(&desc);
    // One round places rectangles, removes every other one, places again, then removes all or clears.
    auto round = [&](bool clear) {
        PrRandom random{.state = 3};
        PrIRect live[kMaxLive];
        uint32_t count = 0;
        for (uint32_t i = 0; i < kMaxLive; ++i) {
            PrUVec2 extent{1 + prRandomU32Below(&random, 30), 1 + prRandomU32Below(&random, 30)};
            if (prRectPackPlace(pack, extent, &live[count]))
                ++count;
        }
        uint32_t kept = 0;
        for (uint32_t i = 0; i < count; ++i) {
            if (i % 2 == 0)
                prRectPackRemove(pack, live[i]);
            else
                live[kept++] = live[i];
        }
        for (uint32_t i = 0; i < count / 2; ++i) {
            PrUVec2 extent{1 + prRandomU32Below(&random, 30), 1 + prRandomU32Below(&random, 30)};
            if (prRectPackPlace(pack, extent, &live[kept]))
                ++kept;
        }
        count = kept;
        if (clear) {
            prRectPackClear(pack);
            return;
        }
        for (uint32_t i = 0; i < count; ++i)
            prRectPackRemove(pack, live[i]);
    };
    round(false);
    round(true);
    uint64_t bytes = prRectPackInfo(pack).bytes;
    CHECK(bytes != 0);
    for (uint32_t k = 0; k < 8; ++k) {
        round(k % 2 == 0);
        CHECK(prRectPackInfo(pack).bytes == bytes);
    }
    prRectPackDestroy(pack);
}
