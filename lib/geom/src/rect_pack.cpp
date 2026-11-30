// A packer of rectangles into an extent, such as the slots of a texture shared by many small images.

#include "pr/rect_pack.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/raw_array.h"

namespace pr_impl {

namespace {

// A free run of a shelf's columns.
struct PackRun {
    uint32_t x;
    uint32_t width;
};

// A row of the extent. Its free runs are in order of their columns, and no two touch.
struct PackShelf {
    uint32_t y;
    uint32_t height;
    uint32_t rects;             // the rectangles placed on it and not removed
    RawArray<PackRun> free;
};

// The shelves in use are the first `shelfCount` of `shelves`, in order of their rows. The entries past them keep the
// storage of their free runs for the shelves that open later, so that storage does not grow when the same operations
// repeat.
struct RectPack {
    PrRectPackDesc desc;
    RawArray<PackShelf> shelves;
    uint32_t shelfCount;
    uint32_t top;               // the first row below every shelf
    uint32_t rects;
};

// Returns the height of the shelves that take a reservation `height` rows tall, under the PowerOfTwo rule.
uint32_t classOf(const RectPack& p, uint32_t height) {
    uint32_t shelf = p.desc.minShelfHeight > 0 ? p.desc.minShelfHeight : 1;
    while (shelf < height)
        shelf *= 2;
    return shelf;
}

// Returns true if a shelf `shelf` rows tall takes a reservation `height` rows tall.
bool takes(const RectPack& p, uint32_t shelf, uint32_t height) {
    if (p.desc.shelves == PrRectPackShelves_PowerOfTwo)
        return shelf == classOf(p, height);
    return height <= shelf && uint64_t(height) * 4 >= uint64_t(shelf) * 3;
}

// Takes `width` columns of the shelf's free runs, from the first run wide enough. Returns false if none is.
bool takeColumns(PackShelf& shelf, uint32_t width, uint32_t* x) {
    for (uint32_t i = 0; i < shelf.free.count; ++i) {
        PackRun& run = shelf.free.data[i];
        if (run.width < width)
            continue;
        *x = run.x;
        run.x += width;
        run.width -= width;
        if (run.width == 0)
            shelf.free.erase(i);
        return true;
    }
    return false;
}

// Returns the columns to the shelf's free runs, merged with the runs that they touch.
void freeColumns(PackShelf& shelf, uint32_t x, uint32_t width) {
    uint32_t at = 0;
    while (at < shelf.free.count && shelf.free.data[at].x < x)
        ++at;
    PR_ASSERT(at == shelf.free.count || x + width <= shelf.free.data[at].x);
    PR_ASSERT(at == 0 || shelf.free.data[at - 1].x + shelf.free.data[at - 1].width <= x);
    shelf.free.insert(at, PackRun{x, width});
    if (at + 1 < shelf.free.count && x + width == shelf.free.data[at + 1].x) {
        shelf.free.data[at].width += shelf.free.data[at + 1].width;
        shelf.free.erase(at + 1);
    }
    if (at > 0 && shelf.free.data[at - 1].x + shelf.free.data[at - 1].width == x) {
        shelf.free.data[at - 1].width += shelf.free.data[at].width;
        shelf.free.erase(at);
    }
}

// Opens a shelf `height` rows tall below the others, whose columns are all free. Returns null if it does not fit.
PackShelf* PR_NULLABLE openShelf(RectPack& p, uint32_t height) {
    if (height > p.desc.extent.y - p.top)
        return nullptr;
    if (p.shelfCount == p.shelves.count)
        p.shelves.push(PackShelf{});
    PackShelf& shelf = p.shelves.data[p.shelfCount++];
    shelf.y = p.top;
    shelf.height = height;
    shelf.rects = 0;
    shelf.free.clear();
    shelf.free.push(PackRun{0, p.desc.extent.x});
    p.top += height;
    return &shelf;
}

// Returns the index of the shelf in use whose first row is `y`.
uint32_t shelfAt(const RectPack& p, uint32_t y) {
    uint32_t lo = 0;
    uint32_t hi = p.shelfCount;
    while (hi - lo > 1) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (p.shelves.data[mid].y <= y)
            lo = mid;
        else
            hi = mid;
    }
    PR_ASSERT(lo < p.shelfCount && p.shelves.data[lo].y == y);
    return lo;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrRectPack : RectPack {};

PrRectPackDesc prRectPackDescDefault(PrUVec2 extent) {
    return PrRectPackDesc{.extent = extent, .alignment = 1, .shelves = PrRectPackShelves_Fitted};
}

PrRectPack* prRectPackCreate(const PrRectPackDesc* desc) {
    PR_ASSERT(desc->alignment != 0);
    PR_ASSERT(desc->shelves != PrRectPackShelves_PowerOfTwo || (desc->minShelfHeight & (desc->minShelfHeight - 1)) == 0);
    PrRectPack* pack = allocZeroed<PrRectPack>();
    pack->desc = *desc;
    return pack;
}

void prRectPackDestroy(PrRectPack* PR_NULLABLE pack) {
    if (pack == nullptr)
        return;
    for (PackShelf& shelf : pack->shelves.span())
        shelf.free.reset();
    pack->shelves.reset();
    prMemoryFree(pack);
}

void prRectPackClear(PrRectPack* pack) {
    pack->shelfCount = 0;
    pack->top = 0;
    pack->rects = 0;
}

bool prRectPackPlace(PrRectPack* pack, PrUVec2 extent, PrIRect* out) {
    PR_ASSERT(extent.x > 0 && extent.y > 0);
    RectPack& p = *pack;
    uint64_t gutters = uint64_t(p.desc.gutter) * 2;
    if (extent.x + gutters > p.desc.extent.x || extent.y + gutters > p.desc.extent.y)
        return false;
    uint32_t width = alignUp(extent.x + uint32_t(gutters), p.desc.alignment);
    uint32_t height = extent.y + uint32_t(gutters);
    if (width > p.desc.extent.x)
        return false;
    PackShelf* found = nullptr;
    uint32_t x = 0;
    for (uint32_t i = 0; i < p.shelfCount && found == nullptr; ++i) {
        PackShelf& shelf = p.shelves.data[i];
        if (takes(p, shelf.height, height) && takeColumns(shelf, width, &x))
            found = &shelf;
    }
    if (found == nullptr) {
        uint32_t opened = p.desc.shelves == PrRectPackShelves_PowerOfTwo ? classOf(p, height) : height;
        found = openShelf(p, opened);
        if (found == nullptr)
            return false;
        takeColumns(*found, width, &x);
    }
    ++found->rects;
    ++p.rects;
    int32_t left = int32_t(x + p.desc.gutter);
    int32_t top = int32_t(found->y + p.desc.gutter);
    *out = PrIRect{left, top, left + int32_t(extent.x), top + int32_t(extent.y)};
    return true;
}

void prRectPackRemove(PrRectPack* pack, PrIRect rect) {
    RectPack& p = *pack;
    PR_ASSERT(rect.left >= int32_t(p.desc.gutter) && rect.top >= int32_t(p.desc.gutter) && rect.right > rect.left);
    uint32_t x = uint32_t(rect.left) - p.desc.gutter;
    uint32_t y = uint32_t(rect.top) - p.desc.gutter;
    uint32_t width = alignUp(uint32_t(rect.right - rect.left) + p.desc.gutter * 2, p.desc.alignment);
    PackShelf& shelf = p.shelves.data[shelfAt(p, y)];
    PR_ASSERT(shelf.rects != 0 && p.rects != 0);
    freeColumns(shelf, x, width);
    --shelf.rects;
    --p.rects;
    // The empty shelves at the bottom give their rows back.
    while (p.shelfCount != 0 && p.shelves.data[p.shelfCount - 1].rects == 0) {
        --p.shelfCount;
        p.top = p.shelves.data[p.shelfCount].y;
    }
}

PrRectPackInfo prRectPackInfo(const PrRectPack* pack) {
    uint64_t bytes = uint64_t(pack->shelves.capacity) * sizeof(PackShelf);
    for (const PackShelf& shelf : pack->shelves.span())
        bytes += uint64_t(shelf.free.capacity) * sizeof(PackRun);
    return PrRectPackInfo{.rects = pack->rects, .shelves = pack->shelfCount, .height = pack->top, .bytes = bytes};
}
