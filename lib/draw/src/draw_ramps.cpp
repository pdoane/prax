// The planner's cache of gradient ramps. Each ramp lives in one allocation of its own, which starts with its table, so
// that a stream's reference to the table names the allocation, and holds the inputs that it was built from, to tell
// ramps of one hash apart, then its stops, pieces and colors. The cache and each stream that holds the table count as
// references, and the last release frees it.

#include "draw/src/draw_ramps.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/draw_plan.h"
#include "pr/float.h"
#include "pr/hash_index.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/raw_array.h"

#include "draw/src/draw_lower.h"
#include "draw/src/draw_planner.h"

namespace pr_impl {

namespace {

// The plans after which a ramp that no plan painted is dropped, at the sweep that each of that many plans begins with,
// so that a plan does not look at every ramp.
constexpr uint64_t kIdlePlans = 16;

struct Entry {
    PrDrawRampTable table;      // first, so that a stream's table is its entry
    uint32_t references;
    DrawRamp ramp;
    PrDrawBrush brush;          // the inputs that the ramp is built from, with its stops in the allocation
    PrColor color;
    uint64_t used;              // the plan that last painted it
};

Entry* entryOf(const PrDrawRampTable* table) {
    return reinterpret_cast<Entry*>(const_cast<PrDrawRampTable*>(table));
}

// Returns the offset of an array of `count` T after `bytes` of the allocation, which it advances past the array.
template <typename T>
size_t placeArray(size_t* bytes, uint32_t count) {
    size_t at = alignUp(*bytes, size_t(16));
    *bytes = at + sizeof(T) * size_t(count);
    return at;
}

} // namespace

struct DrawRamps {
    RawArray<Entry*> entries;
    HashIndex index;            // `entries`, by the hash of their keys
    uint64_t plan;
    RawArray<PrDrawRampPiece> pieces;   // scratch: a ramp's pieces and colors as they are built
    RawArray<PrColor> colors;
};

DrawRamps* drawRampsCreate() {
    return allocZeroed<DrawRamps>();
}

void drawRampsDestroy(DrawRamps* PR_NULLABLE ramps) {
    if (ramps == nullptr)
        return;
    for (Entry* e : ramps->entries)
        drawRampRelease(&e->table);
    ramps->entries.reset();
    ramps->index.reset();
    ramps->pieces.reset();
    ramps->colors.reset();
    prMemoryFree(ramps);
}

void drawRampsBegin(DrawRamps* ramps) {
    if (++ramps->plan % kIdlePlans != 0)
        return;
    uint32_t kept = 0;
    for (Entry* e : ramps->entries) {
        if (e->references == 1 && e->used + kIdlePlans < ramps->plan)
            drawRampRelease(&e->table);
        else
            ramps->entries.data[kept++] = e;
    }
    if (kept == ramps->entries.count)
        return;
    ramps->entries.count = kept;
    ramps->index.clear();
    for (uint32_t i = 0; i < kept; ++i)
        ramps->index.insert(KeyIndex::hashOf(ramps->entries.data[i]->table.key), i);
}

void drawRampRetain(const PrDrawRampTable* table) {
    ++entryOf(table)->references;
}

void drawRampRelease(const PrDrawRampTable* table) {
    Entry* e = entryOf(table);
    if (--e->references == 0)
        prMemoryFree(e);
}

const DrawRamp& drawRampOf(DrawRamps* ramps, const PrDrawBrush* brush, PrColor color) {
    uint64_t key = drawGradientRampHash(brush, color);
    uint32_t hash = KeyIndex::hashOf(key);
    uint32_t found = ramps->index.find(hash, [&](uint32_t at) {
        const Entry* e = ramps->entries.data[at];
        return e->table.key == key && drawGradientRampEquals(&e->brush, e->color, brush, color);
    });
    if (found != kHashMissing) {
        Entry* e = ramps->entries.data[found];
        e->used = ramps->plan;
        return e->ramp;
    }
    RawArray<PrDrawRampPiece>& pieces = ramps->pieces;
    RawArray<PrColor>& colors = ramps->colors;
    pieces.resize(prDrawGradientRampMaxPieces(brush->stopCount));
    colors.resize(prDrawGradientRampMaxColors(brush->stopCount, kDrawRampResolution));
    uint32_t pieceCount = prDrawGradientRamp(brush, color, PrColorSpace_Srgb, kDrawRampResolution, pieces.data,
        colors.data);
    uint32_t colorCount = pieceCount != 0 ? pieces.data[pieceCount - 1].first + pieces.data[pieceCount - 1].count : 0;
    // A gradient that does not extend is transparent before 0 and past 1: its end pieces are of a color of their own.
    if (brush->extend == PrDrawExtend_None && pieceCount >= 2) {
        colors.resize(colorCount + 1);
        colors.data[colorCount] = PrColor{0, 0, 0, 0};
        pieces.data[0].first = colorCount;
        pieces.data[0].count = 1;
        pieces.data[pieceCount - 1].first = colorCount;
        pieces.data[pieceCount - 1].count = 1;
        ++colorCount;
    }
    size_t bytes = sizeof(Entry);
    const size_t stopsAt = placeArray<PrDrawColorStop>(&bytes, brush->stopCount);
    const size_t piecesAt = placeArray<PrDrawRampPiece>(&bytes, pieceCount);
    const size_t colorsAt = placeArray<PrColor>(&bytes, colorCount);
    uint8_t* base = static_cast<uint8_t*>(prMemoryAlloc(bytes));
    Entry* e = reinterpret_cast<Entry*>(base);
    PrDrawColorStop* stops = reinterpret_cast<PrDrawColorStop*>(base + stopsAt);
    PrDrawRampPiece* ownPieces = reinterpret_cast<PrDrawRampPiece*>(base + piecesAt);
    PrColor* ownColors = reinterpret_cast<PrColor*>(base + colorsAt);
    if (brush->stopCount != 0)
        prMemCopy(stops, brush->stops, sizeof(PrDrawColorStop) * brush->stopCount);
    if (pieceCount != 0)
        prMemCopy(ownPieces, pieces.data, sizeof(PrDrawRampPiece) * pieceCount);
    for (uint32_t i = 0; i < colorCount; ++i) {
        PrColor c = colors.data[i];
        c.a = prF32Clamp(c.a, 0, 1);
        ownColors[i] = c;
    }
    e->table.key = key;
    prDrawPlanRampTable(ownPieces, pieceCount, &e->table);
    e->references = 1;
    e->ramp = DrawRamp{
        .table = &e->table,
        .pieces = ownPieces,
        .pieceCount = pieceCount,
        .colorCount = colorCount,
        .colors = ownColors,
    };
    e->brush = PrDrawBrush{
        .extend = brush->extend,
        .interpolationSpace = brush->interpolationSpace,
        .hueMethod = brush->hueMethod,
        .interpolationAlpha = brush->interpolationAlpha,
        .stopCount = brush->stopCount,
        .stops = stops,
    };
    e->color = color;
    e->used = ramps->plan;
    ramps->index.insert(hash, ramps->entries.count);
    ramps->entries.push(e);
    return e->ramp;
}

} // namespace pr_impl
