// The color atlas. Pages fill with shelves (PrRectPackShelves_Fitted). An entry stays in its slot while it lives, and a
// page lists the slots of its entries, so that emptying it forgets them alone.

#include "draw/src/draw_color_atlas.h"

#include "pr/alloc.h"
#include "pr/float.h"
#include "pr/hash.h"
#include "pr/hash_index.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/rect_pack.h"

#include "draw/src/draw_planner.h"

namespace pr_impl {

namespace {

// An entry's identity: its glyph's picture, the scale that draws it, and its phase.
PR_NO_PADDING_BEGIN
struct ColorKey {
    uint64_t picture;           // prDrawPictureId
    float scaleX;
    float scaleY;
    uint8_t phaseX;
    uint8_t phaseY;
    uint8_t _pad[6];
};
PR_NO_PADDING_END

struct ColorEntry {
    ColorKey key;
    DrawColorEntry placed;
    bool live;
};

struct Page {
    PrRectPack* pack;
    RawArray<uint32_t> entries;     // the slots of its entries
    uint64_t key;                   // its Kept surface's key, which emptying it changes
    uint64_t found;                 // the plan that last found or added an entry on it
};

uint32_t hashOf(const ColorKey& key) {
    return uint32_t(prHashBytes(&key, sizeof(key), 0));
}

struct Atlas {
    RawArray<Page> pages;
    RawArray<ColorEntry> entries;
    RawArray<uint32_t> free;
    HashIndex index;            // `entries`, by the hash of their keys
    uint64_t plan;              // the plan in progress, counted by drawColorAtlasBegin
    uint64_t keys;              // the keys given out
};

// Returns a key for a page's surface that no other surface of the frame has: distinct from every other page's, and,
// being a hash, from the keys of other Kept surfaces as surely as they are from each other's.
uint64_t nextKey(Atlas* a) {
    return prHashMixKeys(0x636f6c6f72617473ull, ++a->keys);
}

// Empties the page and forgets its entries.
void emptyPage(Atlas* a, Page& page) {
    prRectPackClear(page.pack);
    for (uint32_t slot : page.entries) {
        ColorEntry& e = a->entries.data[slot];
        a->index.erase(hashOf(e.key), slot);
        e.live = false;
        a->free.push(slot);
    }
    page.entries.clear();
    page.key = nextKey(a);
}

// Places a box of `extent` on a page, adding a page, or emptying one that this plan found no entry on, if no page has
// room. Returns false if every page is full and found.
bool place(Atlas* a, PrUVec2 extent, uint32_t* page, PrIRect* box) {
    for (uint32_t i = 0; i < a->pages.count; ++i) {
        if (prRectPackPlace(a->pages.data[i].pack, extent, box)) {
            *page = i;
            return true;
        }
    }
    uint32_t taken = a->pages.count;
    if (a->pages.count < kDrawColorMaxPages) {
        PrRectPackDesc desc = prRectPackDescDefault(PrUVec2{kDrawColorPageSize, kDrawColorPageSize});
        a->pages.push(Page{.pack = prRectPackCreate(&desc), .key = nextKey(a)});
    } else {
        for (taken = 0; taken < a->pages.count && a->pages.data[taken].found == a->plan; ++taken) {
        }
        if (taken == a->pages.count)
            return false;
        emptyPage(a, a->pages.data[taken]);
    }
    if (!prRectPackPlace(a->pages.data[taken].pack, extent, box))
        return false;
    *page = taken;
    return true;
}

} // namespace

struct DrawColorAtlas : Atlas {};

DrawColorAtlas* drawColorAtlasCreate(void) {
    return allocZeroed<DrawColorAtlas>();
}

void drawColorAtlasDestroy(DrawColorAtlas* PR_NULLABLE atlas) {
    if (atlas == nullptr)
        return;
    for (Page& page : atlas->pages) {
        prRectPackDestroy(page.pack);
        page.entries.reset();
    }
    atlas->pages.reset();
    atlas->entries.reset();
    atlas->free.reset();
    atlas->index.reset();
    prMemoryFree(atlas);
}

void drawColorAtlasBegin(DrawColorAtlas* atlas, const DrawKeptTable& kept, bool redraw) {
    ++atlas->plan;
    for (Page& page : atlas->pages) {
        bool held = kept.index.find(page.key, [&](uint32_t at) { return kept.surfaces.data[at].key; }) != kHashMissing;
        if (redraw || !held)
            emptyPage(atlas, page);
    }
}

bool drawColorAtlasFind(DrawColorAtlas* atlas, const PrDrawPicture* picture, PrAffine2 linear, DrawPhase phase,
        DrawColorEntry* out) {
    ColorKey key{
        .picture = prDrawPictureId(picture),
        .scaleX = linear.a,
        .scaleY = linear.d,
        .phaseX = phase.x,
        .phaseY = phase.y,
    };
    uint32_t hash = hashOf(key);
    uint32_t found = atlas->index.find(hash, [&](uint32_t i) {
        return prMemEquals(&atlas->entries.data[i].key, &key, sizeof(key));
    });
    if (found != kHashMissing) {
        *out = atlas->entries.data[found].placed;
        atlas->pages.data[out->page].found = atlas->plan;
        return true;
    }
    // The picture's bounds at the scale, from the pixel that holds the glyph's origin, a pixel larger on each side for
    // the edges that its antialiasing reaches.
    PrDrawPictureFacts facts = prDrawPictureFacts(picture);
    if (facts.unbounded || prRectIsEmpty(facts.bounds))
        return false;
    PrAffine2 local = linear;
    PrVec2 offset = drawPhaseOffset(phase);
    local.e = offset.x;
    local.f = offset.y;
    PrRect bounds = prAffine2MapRect(local, facts.bounds);
    float size = float(kDrawColorPageSize);
    if (!(bounds.right - bounds.left + 2 <= size) || !(bounds.bottom - bounds.top + 2 <= size))
        return false;
    int32_t left = int32_t(prF32Floor(bounds.left)) - 1;
    int32_t top = int32_t(prF32Floor(bounds.top)) - 1;
    PrUVec2 extent{
        uint32_t(int32_t(prF32Ceil(bounds.right)) + 1 - left),
        uint32_t(int32_t(prF32Ceil(bounds.bottom)) + 1 - top),
    };
    uint32_t page = 0;
    PrIRect box{};
    if (extent.x > kDrawColorPageSize || extent.y > kDrawColorPageSize || !place(atlas, extent, &page, &box))
        return false;
    uint32_t slot = 0;
    if (atlas->free.count != 0) {
        slot = atlas->free.last();
        atlas->free.pop();
    } else {
        slot = atlas->entries.count;
        atlas->entries.push(ColorEntry{});
    }
    *out = DrawColorEntry{
        .texel = {uint32_t(box.left), uint32_t(box.top)},
        .extent = extent,
        .origin = {left, top},
        .page = page,
        .slot = slot,
    };
    atlas->entries.data[slot] = ColorEntry{key, *out, true};
    atlas->index.insert(hash, slot);
    atlas->pages.data[page].entries.push(slot);
    atlas->pages.data[page].found = atlas->plan;
    out->added = true;
    return true;
}

void drawColorAtlasForget(DrawColorAtlas* atlas, uint32_t slot) {
    ColorEntry& e = atlas->entries.data[slot];
    if (!e.live)
        return;
    atlas->index.erase(hashOf(e.key), slot);
    e.live = false;
    atlas->free.push(slot);
    RawArray<uint32_t>& entries = atlas->pages.data[e.placed.page].entries;
    uint32_t at = entries.find(slot);
    if (at != kArrayMissing)
        entries.erase(at);
}

uint64_t drawColorAtlasPageKey(const DrawColorAtlas* atlas, uint32_t page) {
    return atlas->pages.data[page].key;
}

PrAffine2 drawColorEntryPlace(const DrawColorEntry& entry, PrAffine2 linear, DrawPhase phase) {
    PrVec2 offset = drawPhaseOffset(phase);
    linear.e = float(int32_t(entry.texel.x) - entry.origin.x) + offset.x;
    linear.f = float(int32_t(entry.texel.y) - entry.origin.y) + offset.y;
    return linear;
}

} // namespace pr_impl
