// Virtual lists (pr/layout_virtual_list.h).

#include "pr/layout_virtual_list.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/float.h"
#include "pr/mem.h"
#include "pr/raw_array.h"

namespace pr_impl {

namespace {

// The most items in a chunk. A lookup walks chunks, and a change moves the sizes of one chunk. A chunk that a list
// fills from scratch holds half as many, so that it has room to grow before it splits.
constexpr uint32_t kChunkItems = 512;

// How much a size must change by to count as a change, in px.
constexpr float kSizeTolerance = 0.01f;

// The sizes of a run of items, and their sum.
struct VirtualChunk {
    RawArray<float> sizes;
    double sum;

    void reset() { sizes.reset(); }
};

// A list (PrLayoutVirtualList): a sum tree of two levels over the sizes of its items, which always has a chunk, and its
// scroll position.
struct LayoutVirtualList {
    PrLayoutVirtualListSizeFn estimate;
    void* PR_NULLABLE context;

    RawArray<VirtualChunk> chunks;
    uint32_t count;
    double total;
    uint32_t cursor;                // the chunk last read
    uint32_t cursorItem;            // its first item
    double cursorStart;             // where it starts

    PrLayoutVirtualListPort port;
    uint32_t anchor;                // the item of the scroll position
    double into;                    // how far into it the scrollport starts, or for no items, the offset

    void rewind() {
        cursor = 0;
        cursorItem = 0;
        cursorStart = 0;
    }

    // Moves the cursor to the chunk that holds `item`, and returns the item's index in it. An item past the last is in
    // the last chunk, after its items.
    uint32_t seek(uint32_t item) {
        while (item < cursorItem) {
            --cursor;
            cursorItem -= chunks.data[cursor].sizes.count;
            cursorStart -= chunks.data[cursor].sum;
        }
        while (cursor + 1 < chunks.count && item >= cursorItem + chunks.data[cursor].sizes.count) {
            cursorItem += chunks.data[cursor].sizes.count;
            cursorStart += chunks.data[cursor].sum;
            ++cursor;
        }
        return item - cursorItem;
    }

    // Returns a chunk of the estimates of `items` items from `first`.
    VirtualChunk estimated(uint32_t first, uint32_t items) {
        VirtualChunk chunk{};
        chunk.sizes.resize(items);
        for (uint32_t i = 0; i < items; ++i) {
            float size = estimate(context, first + i);
            chunk.sizes.data[i] = size;
            chunk.sum += double(size);
        }
        return chunk;
    }

    // Returns chunks of the estimates of `size` items from `first`, half full.
    void estimatedChunks(uint32_t first, uint32_t size, RawArray<VirtualChunk>& out) {
        for (uint32_t at = 0; at < size; at += kChunkItems / 2) {
            uint32_t part = size - at < kChunkItems / 2 ? size - at : kChunkItems / 2;
            out.push(estimated(first + at, part));
        }
    }

    // Removes `removed` sizes from a chunk at `i`.
    void trim(VirtualChunk& chunk, uint32_t i, uint32_t removed) {
        double gone = 0;
        for (uint32_t k = 0; k < removed; ++k)
            gone += double(chunk.sizes.data[i + k]);
        chunk.sizes.erase(i, removed);
        chunk.sum -= gone;
        total -= gone;
        count -= removed;
    }

    // Removes the items, trimming the chunks at either end of them and erasing the chunks between in one move. A chunk
    // left empty goes, unless it is the list's last.
    void remove(uint32_t at, uint32_t removed) {
        if (removed == 0)
            return;
        uint32_t i = seek(at);
        uint32_t first = cursor;
        VirtualChunk& head = chunks.data[first];
        uint32_t part = head.sizes.count - i < removed ? head.sizes.count - i : removed;
        trim(head, i, part);
        removed -= part;
        uint32_t whole = first + 1;
        uint32_t past = whole;
        for (; past < chunks.count && chunks.data[past].sizes.count <= removed; ++past) {
            VirtualChunk& chunk = chunks.data[past];
            removed -= chunk.sizes.count;
            count -= chunk.sizes.count;
            total -= chunk.sum;
            chunk.reset();
        }
        chunks.erase(whole, past - whole);
        if (removed != 0)
            trim(chunks.data[whole], 0, removed);
        if (head.sizes.count == 0 && chunks.count > 1) {
            head.reset();
            chunks.erase(first);
        }
        rewind();
    }

    void insert(uint32_t at, uint32_t added) {
        if (added == 0)
            return;
        uint32_t i = seek(at);
        VirtualChunk& chunk = chunks.data[cursor];
        if (chunk.sizes.count + added <= kChunkItems) {
            // Within the chunk.
            VirtualChunk fresh = estimated(at, added);
            uint32_t tail = chunk.sizes.count - i;
            chunk.sizes.resize(chunk.sizes.count + added);
            prMemMove(chunk.sizes.data + i + added, chunk.sizes.data + i, tail * sizeof(float));
            prMemCopy(chunk.sizes.data + i, fresh.sizes.data, added * sizeof(float));
            chunk.sum += fresh.sum;
            total += fresh.sum;
            count += added;
            fresh.reset();
            return;
        }
        // The chunk splits at `at`, and chunks of the new items go between its halves. A lower half that is empty goes.
        RawArray<VirtualChunk> between;
        estimatedChunks(at, added, between);
        for (uint32_t k = 0; k < between.count; ++k)
            total += between.data[k].sum;
        count += added;
        VirtualChunk upper{};
        upper.sizes.append(chunk.sizes.data + i, chunk.sizes.count - i);
        for (uint32_t k = 0; k < upper.sizes.count; ++k)
            upper.sum += double(upper.sizes.data[k]);
        chunk.sizes.count = i;
        chunk.sum -= upper.sum;
        if (upper.sizes.count != 0)
            between.push(upper);
        uint32_t lower = cursor;
        if (i == 0) {
            chunk.reset();
            chunks.erase(lower);
        } else {
            ++lower;
        }
        for (uint32_t k = 0; k < between.count; ++k)
            chunks.insert(lower + k, between.data[k]);
        between.reset();
        rewind();
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrLayoutVirtualList : LayoutVirtualList {};

PrLayoutVirtualList* prLayoutVirtualListCreate(PrLayoutVirtualListSizeFn estimate, void* PR_NULLABLE context) {
    PrLayoutVirtualList* list = allocZeroed<PrLayoutVirtualList>();
    list->estimate = estimate;
    list->context = context;
    list->chunks.push(VirtualChunk{});
    return list;
}

void prLayoutVirtualListDestroy(PrLayoutVirtualList* PR_NULLABLE list) {
    if (list == nullptr)
        return;
    for (uint32_t i = 0; i < list->chunks.count; ++i)
        list->chunks.data[i].reset();
    list->chunks.reset();
    prMemoryFree(list);
}

void prLayoutVirtualListSetEstimate(PrLayoutVirtualList* list, PrLayoutVirtualListSizeFn estimate, void* PR_NULLABLE context) {
    list->estimate = estimate;
    list->context = context;
}

void prLayoutVirtualListReset(PrLayoutVirtualList* list, uint32_t count) {
    for (uint32_t i = 0; i < list->chunks.count; ++i)
        list->chunks.data[i].reset();
    list->chunks.clear();
    list->estimatedChunks(0, count, list->chunks);
    if (list->chunks.count == 0)
        list->chunks.push(VirtualChunk{});
    list->count = count;
    list->total = 0;
    for (uint32_t i = 0; i < list->chunks.count; ++i)
        list->total += list->chunks.data[i].sum;
    list->rewind();
    list->anchor = list->anchor < count ? list->anchor : (count != 0 ? count - 1 : 0);
}

void prLayoutVirtualListSplice(PrLayoutVirtualList* list, uint32_t at, uint32_t removed, uint32_t added) {
    PR_ASSERT(at <= list->count && removed <= list->count - at);
    // The scroll position of a list of no items names no item, and stays at the start as items arrive.
    bool empty = list->count == 0;
    list->remove(at, removed);
    list->insert(at, added);
    if (empty) {
        list->anchor = 0;
        list->into = -list->port.before;
    } else if (list->anchor >= at + removed)
        list->anchor = list->anchor - removed + added;
    else if (list->anchor >= at)
        list->anchor = at;
    if (list->anchor >= list->count)
        list->anchor = list->count != 0 ? list->count - 1 : 0;
}

bool prLayoutVirtualListSetSize(PrLayoutVirtualList* list, uint32_t item, float size) {
    PR_ASSERT(item < list->count);
    uint32_t i = list->seek(item);
    VirtualChunk& chunk = list->chunks.data[list->cursor];
    float was = chunk.sizes.data[i];
    double change = double(size) - double(was);
    chunk.sizes.data[i] = size;
    chunk.sum += change;
    list->total += change;
    return prF32Abs(size - was) > kSizeTolerance;
}

uint32_t prLayoutVirtualListCount(const PrLayoutVirtualList* list) {
    return list->count;
}

float prLayoutVirtualListItemSize(PrLayoutVirtualList* list, uint32_t item) {
    PR_ASSERT(item < list->count);
    uint32_t i = list->seek(item);
    return list->chunks.data[list->cursor].sizes.data[i];
}

double prLayoutVirtualListStart(PrLayoutVirtualList* list, uint32_t item) {
    PR_ASSERT(item <= list->count);
    if (item == list->count)
        return list->total;
    uint32_t i = list->seek(item);
    double start = list->cursorStart;
    const float* sizes = list->chunks.data[list->cursor].sizes.data;
    for (uint32_t k = 0; k < i; ++k)
        start += double(sizes[k]);
    return start;
}

double prLayoutVirtualListLength(const PrLayoutVirtualList* list) {
    return list->total;
}

uint32_t prLayoutVirtualListItemAt(PrLayoutVirtualList* list, double offset) {
    if (list->count == 0)
        return 0;
    LayoutVirtualList& l = *list;
    while (l.cursor > 0 && offset < l.cursorStart) {
        --l.cursor;
        l.cursorItem -= l.chunks.data[l.cursor].sizes.count;
        l.cursorStart -= l.chunks.data[l.cursor].sum;
    }
    while (l.cursor + 1 < l.chunks.count && offset >= l.cursorStart + l.chunks.data[l.cursor].sum) {
        l.cursorItem += l.chunks.data[l.cursor].sizes.count;
        l.cursorStart += l.chunks.data[l.cursor].sum;
        ++l.cursor;
    }
    const VirtualChunk& chunk = l.chunks.data[l.cursor];
    double start = l.cursorStart;
    uint32_t i = 0;
    while (i + 1 < chunk.sizes.count && start + double(chunk.sizes.data[i]) <= offset)
        start += double(chunk.sizes.data[i++]);
    return l.cursorItem + i;
}

void prLayoutVirtualListSetPort(PrLayoutVirtualList* list, PrLayoutVirtualListPort port) {
    bool least = prLayoutVirtualListOffset(list) <= -list->port.before;
    list->port = port;
    if (least) {
        list->anchor = 0;
        list->into = -port.before;
    }
}

double prLayoutVirtualListOffset(PrLayoutVirtualList* list) {
    if (list->count == 0)
        return list->into;
    return prLayoutVirtualListStart(list, list->anchor) + list->into;
}

void prLayoutVirtualListScrollTo(PrLayoutVirtualList* list, double offset) {
    double greatest = list->total + list->port.after - list->port.size;
    offset = offset > greatest ? greatest : offset;
    offset = offset < -list->port.before ? -list->port.before : offset;
    list->anchor = prLayoutVirtualListItemAt(list, offset);
    list->into = list->count != 0 ? offset - prLayoutVirtualListStart(list, list->anchor) : offset;
}

void prLayoutVirtualListReveal(PrLayoutVirtualList* list, double start, double end) {
    double offset = prLayoutVirtualListOffset(list);
    double size = end - start;
    double port = list->port.size;
    if (start < offset || (end > offset + port && size > port && start > offset))
        prLayoutVirtualListScrollTo(list, start);
    else if (end > offset + port && size <= port)
        prLayoutVirtualListScrollTo(list, end - port);
}

PrLayoutVirtualListWindow prLayoutVirtualListWindow(PrLayoutVirtualList* list, double overscan) {
    if (list->count == 0)
        return PrLayoutVirtualListWindow{};
    double offset = prLayoutVirtualListOffset(list);
    uint32_t first = prLayoutVirtualListItemAt(list, offset - overscan);
    double bottom = offset + list->port.size + overscan;
    uint32_t end = first;
    for (double start = prLayoutVirtualListStart(list, first); end < list->count && start < bottom; ++end)
        start += double(prLayoutVirtualListItemSize(list, end));
    return PrLayoutVirtualListWindow{first, end};
}
