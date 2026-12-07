// The heap's cells, names and strings, and the mark-and-sweep collector, which keeps a wrapper with state alive while
// its opaque root is.
//
// Cells live in pages of one size class each, and a page's cells that are free link each size class's free list, which
// allocation takes from first. Pages are carved from reservations of address space, aligned to their size, and
// committed as they are needed. A sweep visits each page's cells in order: it finalizes a cell that is not marked and
// links it free, clears the page's marks, and keeps a page that holds no live cell for allocation, or gives its memory
// back to the system.

#include "js/src/js_heap.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/count_of.h"
#include "pr/hash.h"
#include "pr/integer.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/regex.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/time.h"
#include "pr/time_zones.h"
#include "pr/unicode.h"
#include "pr/utf8.h"
#include "pr/vmem.h"

#include "js/src/js_api.h"
#include "js/src/js_class.h"
#include "js/src/js_collection.h"
#include "js/src/js_interp.h"
#include "js/src/js_module.h"
#include "js/src/js_regexp.h"
#include "js/src/js_symbol.h"
#include "js/src/js_typed_array.h"
#include "js/src/js_weak_ref.h"

namespace pr_impl {

// The marks of a minor collection, which a check compares a full mark with: each page's words, by the page, and the
// large cells that it marked.
struct JsVerify {
    PrStringView checked;               // what made the marks under check, for a report
    RawArray<uint64_t> words;
    JsHashTable pages;               // a page to the index of its first word
    JsHashTable large;               // the large cells that it marked
};

namespace {

// The values that the stack commits at a time: half a megabyte, a whole number of pages.
constexpr uint32_t kStackChunk = 1u << 16;

// The boundary that a page's first cell starts on: the longest cache line of the machines that the heap runs on, 128
// bytes on Apple's and 64 on most others.
constexpr size_t kCellAlignment = 128;

// The size of each class, ascending. A class past 128 bytes is a multiple of 64, so that each of its cells, which start
// at a multiple of its size from a page's first cell, spans no more cache lines than its size needs, on a machine with
// either line: a cell is read at both ends, as an object's shape and its host handle are. A smaller cell crosses at
// most one line's boundary, so its classes are finer, and waste less.
constexpr uint16_t kSizeClasses[] = {
    16, 32, 48, 64, 80, 96, 112, 128,
    192, 256, 320, 384, 448, 512, 640, 768, 1024, 1280, 1536, 2048,
};
static_assert(countOf(kSizeClasses) == kJsSizeClassCount);
static_assert(kSizeClasses[kJsSizeClassCount - 1] == kJsLargestSmallCell);

// The size class of each size, by its granules.
struct SizeClassTable {
    uint8_t classes[kJsLargestSmallCell / kJsGranule + 1];

    constexpr SizeClassTable() : classes() {
        uint8_t at = 0;
        for (size_t granules = 0; granules < countOf(classes); ++granules) {
            while (kSizeClasses[at] < granules * kJsGranule)
                ++at;
            classes[granules] = at;
        }
    }
};
constexpr SizeClassTable kSizeClassOf;

// The offset of a page's first cell.
constexpr uint32_t kPageFirst = uint32_t(alignUp(sizeof(JsPage), kCellAlignment));

// The bytes of a free cell that hold its kind and link. The rest of it is poisoned under AddressSanitizer, so that a
// use of a cell after the sweep frees it is caught.
constexpr size_t kFreeHeader = sizeof(JsFreeCell);
static_assert(kFreeHeader <= kSizeClasses[0]);

// Makes a cell of a page free, and links it at `*tail`.
void linkFree(JsCell* cell, uint32_t size, JsFreeCell**& tail) {
    JsFreeCell* free = static_cast<JsFreeCell*>(cell);
    free->kind = JsCellKind_Free;
    free->nextFree = nullptr;
    prMemPoison(reinterpret_cast<uint8_t*>(cell) + kFreeHeader, size - kFreeHeader);
    *tail = free;
    tail = &free->nextFree;
}

// The cell at index `i` of a page.
JsCell* pageCell(JsPage* page, uint32_t i) {
    return reinterpret_cast<JsCell*>(reinterpret_cast<uint8_t*>(page) + page->first + size_t(i) * page->cellSize);
}

// The pages of a reservation, which reserves a page more than these so that they can start at a multiple of the page
// size. The rest of the reservation is address space and nothing more.
constexpr uint32_t kChunkPages = 64;
constexpr size_t kChunkReservation = (kChunkPages + 1) * kJsPageSize;

// Returns a committed page, whose bytes are any: an empty one, or one of a reservation, which is made if there is none.
JsPage* takePage(JsHeap* heap) {
    if (heap->emptyPages.count != 0) {
        JsPage* page = heap->emptyPages.last();
        heap->emptyPages.pop();
        return page;
    }
    if (heap->reservedPages.count == 0) {
        void* chunk = prVmemReserve(kChunkReservation);
        heap->chunks.push(chunk);
        uintptr_t first = (uintptr_t(chunk) + kJsPageSize - 1) & ~uintptr_t(kJsPageSize - 1);
        // The lowest page is taken first.
        for (uint32_t i = kChunkPages; i-- > 0;)
            heap->reservedPages.push(reinterpret_cast<JsPage*>(first + size_t(i) * kJsPageSize));
    }
    JsPage* page = heap->reservedPages.last();
    heap->reservedPages.pop();
    prVmemCommit(page, kJsPageSize);
    return page;
}

// Keeps a page that a sweep emptied committed, for allocation to take again before the next sweep, and takes it out of
// the heap's pages.
void keepEmpty(JsHeap* heap, JsPage* page) {
    JsPage* last = heap->pages.last();
    heap->pages.data[page->index] = last;
    last->index = page->index;
    heap->pages.pop();
    prMemUnpoison(page, kJsPageSize);
    heap->emptyPages.push(page);
}

// Gives back to the system the empty pages that allocation did not take since the last sweep. A heap keeps the pages
// that it allocates from between collections, and lets go of what it stopped needing a collection later.
void releaseIdle(JsHeap* heap) {
    for (uint32_t i = 0; i < heap->emptyPages.count; ++i) {
        prVmemDecommit(heap->emptyPages.data[i], kJsPageSize);
        heap->reservedPages.push(heap->emptyPages.data[i]);
    }
    heap->emptyPages.clear();
}

// Adds a page of size class `sizeClass`, which becomes the class's current page: allocation takes its cells in order.
// Its bytes are any, since an empty page of another class may be reused, and allocation zeroes each cell it takes.
void addPage(JsHeap* heap, uint32_t sizeClass) {
    JsPage* page = takePage(heap);
    *page = {
        .heap = heap,
        .cellSize = kSizeClasses[sizeClass],
        .first = kPageFirst,
        .count = uint32_t((kJsPageSize - kPageFirst) / kSizeClasses[sizeClass]),
        .sizeClass = sizeClass,
        .index = heap->pages.count,
        .state = JsPageState_Current,
    };
    heap->pages.push(page);
    uint8_t* first = reinterpret_cast<uint8_t*>(page) + page->first;
    heap->allocators[sizeClass] = {.page = page, .bump = first, .end = first + size_t(page->count) * page->cellSize};
}

// Makes an available page its class's current page, whose free cells allocation takes. The page is young from then.
void makeCurrent(JsHeap* heap, JsPage* page) {
    heap->allocators[page->sizeClass] = {.page = page, .free = page->free};
    page->free = nullptr;
    page->state = JsPageState_Current;
}

// Gives back a class's current page: the cells that allocation did not take, those of its free list and those past its
// bump, become its free cells, and it is available if it has any.
void giveBack(JsHeap* heap, uint32_t sizeClass) {
    JsAllocator& allocator = heap->allocators[sizeClass];
    JsPage* page = allocator.page;
    if (page == nullptr)
        return;
    JsFreeCell* free = allocator.free;
    for (uint8_t* at = allocator.end; at != allocator.bump;) {
        at -= page->cellSize;
        JsFreeCell* cell = reinterpret_cast<JsFreeCell*>(at);
        cell->kind = JsCellKind_Free;
        cell->nextFree = free;
        prMemPoison(at + kFreeHeader, page->cellSize - kFreeHeader);
        free = cell;
    }
    page->free = free;
    page->state = free != nullptr ? JsPageState_Available : JsPageState_Full;
    if (free != nullptr)
        heap->available[sizeClass].push(page);
    allocator = {};
}

// Gives back every class's current page, as a collection does before it sweeps.
void giveBackAll(JsHeap* heap) {
    for (uint32_t c = 0; c < kJsSizeClassCount; ++c)
        giveBack(heap, c);
}

// Zeroes the first `size` bytes of a cell that allocation takes, in whole granules: in place for the sizes of most
// cells.
PR_FORCE_INLINE void zeroCell(void* cell, size_t size) {
    switch ((size + kJsGranule - 1) / kJsGranule) {
        case 1:
            prMemZero(cell, 16);
            return;
        case 2:
            prMemZero(cell, 32);
            return;
        case 3:
            prMemZero(cell, 48);
            return;
        case 4:
            prMemZero(cell, 64);
            return;
        case 5:
            prMemZero(cell, 80);
            return;
        case 6:
            prMemZero(cell, 96);
            return;
        case 7:
            prMemZero(cell, 112);
            return;
        case 8:
            prMemZero(cell, 128);
            return;
        default:
            prMemZero(cell, size);
            return;
    }
}

// The cells allocated between collections that jsMaybeCollect allows, before the heap's own size scales it.
constexpr uint32_t kCollectionInterval = 100000;

// The bytes that the thread allocates past the last full collection, after which the next collection is full.
constexpr size_t kFullCollectionBytes = kJsCollectionBytes * 16;

// The fewest cells past which a collection is full: a full collection waits until the heap holds twice what the last
// one left, and at least this many.
constexpr uint32_t kFullInterval = 400000;

// The external memory (jsHeapAdjustExternal) past what the last full collection left, and past as much again, after
// which the next collection is full.
constexpr uint64_t kExternalInterval = 64u << 20;

// The realms that the host releases (prJsRealmRelease) after which the next collection is full: a released realm is
// likely garbage, which only a full collection frees, and its host's state is memory that no cell counts.
constexpr uint32_t kRealmsBeforeFull = 4;

// A minor collection pays where most young cells die. Where most of them live, as where a program keeps what it makes
// for a while and then drops it, a minor collection marks nearly all that it would promote, and what dies does so in
// the old generation. So a minor collection that sees more than half its young cells live makes the collections after
// it full, each waiting as a collection without generations would, for the allocations of an interval and half the
// heap. A minor collection tries again after one full collection, and after twice as many each time that it pays
// nothing again, up to kMaxMinorBackoff.
constexpr uint32_t kMaxMinorBackoff = 8;

// A full collection's marking runs a step at each kMarkStepInterval cells allocated, and traces kMarkStepRatio cells
// for each, and kMarkStepMinimum besides, so that marking outpaces allocation and ends.
constexpr uint32_t kMarkStepInterval = 16384;
constexpr uint32_t kMarkStepRatio = 8;
constexpr uint32_t kMarkStepMinimum = 512;

// A full collection's sweep runs a step at each kSweepStepInterval cells allocated, which sweeps kSweepStepPages pages,
// beside the pages that allocation sweeps as it needs. A minor collection's sweep runs no steps: allocation reaches
// most of its pages, since they are where the free cells are, and the next collection sweeps the rest before it starts.
constexpr uint32_t kSweepStepInterval = 4096;
constexpr uint32_t kSweepStepPages = 32;

// What a collection does: a minor one, a full one at once, or the final step of a full one that marks incrementally.
enum {
    CollectionKind_Minor,
    CollectionKind_Full,
    CollectionKind_Incremental,
};
typedef uint8_t CollectionKind;

// Mixes every bit of the key into the slot, so that keys that differ only in their low bits, such as the 32-bit hashes
// that key the name table, spread over the table.
uint32_t tableHash(uint64_t key) {
    return uint32_t(prHashFold(key ^ 0xa0761d6478bd642full, 0xe7037ed1a0b428dbull));
}

uint32_t tableSlot(const JsHashTable& table, uint64_t key) {
    uint32_t mask = table.keys.count - 1;
    uint32_t at = tableHash(key) & mask;
    while (table.keys.data[at] != 0 && table.keys.data[at] != key)
        at = (at + 1) & mask;
    return at;
}

void tableGrow(JsHashTable* table) {
    RawArray<uint64_t> oldKeys = table->keys;
    RawArray<uint32_t> oldValues = table->values;
    uint32_t size = oldKeys.count == 0 ? 16 : oldKeys.count * 2;
    table->keys = {};
    table->values = {};
    table->keys.resize(size);
    table->values.resize(size);
    prMemZero(table->keys.data, size_t(size) * sizeof(uint64_t));
    table->count = 0;
    for (uint32_t i = 0; i < oldKeys.count; ++i) {
        if (oldKeys.data[i] != 0)
            table->findOrInsert(oldKeys.data[i], oldValues.data[i]);
    }
    oldKeys.reset();
    oldValues.reset();
}

// Returns true if a lone surrogate's three bytes start at `at` in `text`: a high one, or a low one.
bool highSurrogateAt(PrStringView text, size_t at) {
    return at <= text.size && text.size - at >= 3 && uint8_t(text.data[at]) == 0xed &&
        (uint8_t(text.data[at + 1]) & 0xf0) == 0xa0;
}
bool lowSurrogateAt(PrStringView text, size_t at) {
    return at <= text.size && text.size - at >= 3 && uint8_t(text.data[at]) == 0xed &&
        (uint8_t(text.data[at + 1]) & 0xf0) == 0xb0;
}

// Returns true if a lone high surrogate ends `text`.
bool endsWithHighSurrogate(PrStringView text) {
    return text.size >= 3 && highSurrogateAt(text, text.size - 3);
}

// Returns true if `text` is in a string's form: well-formed WTF-8 with no pair written as its two surrogates. Writes
// its length in UTF-16 code units.
bool textLength(PrStringView text, uint32_t* out) {
    uint32_t length = 0;
    for (size_t at = 0; at < text.size;) {
        if (uint8_t(text.data[at]) < 0x80) {
            ++length;
            ++at;
            continue;
        }
        uint32_t codePoint = 0;
        uint32_t size = prWtf8Decode(text, at, &codePoint);
        uint32_t expected = codePoint < 0x800 ? 2 : codePoint < 0x10000 ? 3 : 4;
        // An ill-formed sequence decodes as U+FFFD without being its three bytes, and a pair written as its two
        // surrogates decodes as the pair's code point, from six bytes.
        if (size != expected)
            return false;
        bool replacement = codePoint == kPrUtf8Replacement;
        if (replacement && (uint8_t(text.data[at + 1]) != 0xbf || uint8_t(text.data[at + 2]) != 0xbd))
            return false;
        if (codePoint >= 0xd800 && codePoint < 0xdc00 && lowSurrogateAt(text, at + 3))
            return false;
        length += codePoint >= 0x10000 ? 2 : 1;
        at += size;
    }
    *out = length;
    return true;
}

uint32_t textHash(PrStringView text) {
    return uint32_t(prHashBytes(text.data, text.size, 0));
}

// Allocates a string of `size` bytes, which the caller writes before it calls finishString.
JsString* newString(JsHeap* heap, uint32_t size) {
    JsString* string = static_cast<JsString*>(jsAllocate(heap, JsCellKind_String, sizeof(JsString) + size));
    string->size = size;
    string->atom = kJsNone;
    return string;
}

char* stringBytes(JsString* string) {
    return reinterpret_cast<char*>(string + 1);
}

JsString* finishString(JsString* string, uint32_t length) {
    string->length = length;
    string->hash = textHash(jsStringView(string));
    return string;
}

// A string of `text`, which is in a string's form and `length` units long. Text past UINT32_MAX bytes, which only a
// host's can be, ends the process (kPrJsMaxStringLength).
JsString* stringOfText(JsHeap* heap, PrStringView text, uint32_t length) {
    if (text.size > UINT32_MAX)
        PR_FATAL("a string's text passed UINT32_MAX bytes");
    JsString* string = newString(heap, uint32_t(text.size));
    if (text.size != 0)
        prMemCopy(stringBytes(string), text.data, text.size);
    return finishString(string, length);
}

// The size from which a concatenation makes a rope rather than copying both texts. A shorter copy costs less than the
// rope's cell and its flattening.
constexpr uint64_t kRopeSize = 64;

// The flat string that holds the first or the last code point of a string: the string itself unless it is a rope, whose
// halves are never empty.
const JsString* firstLeaf(const JsString* string) {
    while (string->form == JsStringForm_Rope)
        string = jsStringRope(string)->left;
    return string;
}

const JsString* lastLeaf(const JsString* string) {
    while (string->form == JsStringForm_Rope)
        string = jsStringRope(string)->right;
    return string;
}

// Returns true if `offset` lies between the halves of a pair in `text`, which is in a string's form: only there does an
// offset before the end fall on a continuation byte.
bool betweenHalves(PrStringView text, uint32_t offset) {
    return offset < text.size && (uint8_t(text.data[offset]) & 0xc0) == 0x80;
}

// The units of a string from one index to another, in parts: a lone low surrogate where the start lies between the
// halves of a pair, the text whole code points span, and a lone high surrogate where the end lies between the halves of
// one.
struct SliceParts {
    uint16_t lead;              // a low surrogate, or 0
    PrStringView body;
    uint32_t bodyLength;
    uint16_t trail;             // a high surrogate, or 0
};

SliceParts sliceParts(const JsString* string, uint32_t start, uint32_t end) {
    SliceParts parts = {};
    if (start >= end)
        return parts;
    PrStringView text = jsStringView(string);
    uint32_t from = jsStringOffset(string, start);
    uint32_t to = jsStringOffset(string, end);
    uint32_t length = end - start;
    if (betweenHalves(text, from)) {
        jsTextUnit(text, from, &parts.lead);
        from += 2;
        --length;
    }
    if (length != 0 && betweenHalves(text, to)) {
        to -= 2;
        jsTextUnit(text, to, &parts.trail);
        --length;
    }
    parts.body = {text.data + from, size_t(to - from)};
    parts.bodyLength = length;
    return parts;
}

// Returns true if a needle can match half of a pair, so that its bytes need not appear in a haystack that it is in.
bool matchesHalves(const JsString* needle) {
    PrStringView text = jsStringView(needle);
    return lowSurrogateAt(text, 0) || (text.size >= 3 && highSurrogateAt(text, text.size - 3));
}

bool unitsMatchAt(const JsString* haystack, const JsString* needle, uint32_t at) {
    for (uint32_t i = 0; i < needle->length; ++i) {
        if (jsStringUnitAt(haystack, at + i) != jsStringUnitAt(needle, i))
            return false;
    }
    return true;
}

// Finds `needle` among the code units of `haystack` that start at `from` and end by `to`, for a needle that ends in a
// surrogate half, which the text of a pair holds within one code point: the first match, or with `last` the last. The
// haystack's units stream once, as Knuth, Morris and Pratt's search reads them, so that the search takes time in
// proportion to the two strings.
uint32_t findUnits(const JsString* haystack, const JsString* needle, uint32_t from, uint32_t to, bool last) {
    uint32_t length = needle->length;
    RawArray<uint16_t> units{};
    units.resize(length);
    jsStringReadUnits(needle, 0, length, units.data);
    // The length of the longest proper prefix of each prefix of the needle that is also its suffix.
    RawArray<uint32_t> border{};
    border.resize(length);
    border.data[0] = 0;
    for (uint32_t i = 1, k = 0; i < length; ++i) {
        while (k != 0 && units.data[i] != units.data[k])
            k = border.data[k - 1];
        if (units.data[i] == units.data[k])
            ++k;
        border.data[i] = k;
    }
    PrStringView text = jsStringView(haystack);
    uint32_t offset = jsStringOffset(haystack, from);
    uint32_t found = kJsNone;
    uint32_t matched = 0;
    for (uint32_t at = from; at < to; ++at) {
        uint16_t unit = 0;
        offset += jsTextUnit(text, offset, &unit);
        while (matched != 0 && unit != units.data[matched])
            matched = border.data[matched - 1];
        if (unit == units.data[matched])
            ++matched;
        if (matched == length) {
            found = at + 1 - length;
            if (!last)
                break;
            matched = border.data[matched - 1];
        }
    }
    units.reset();
    border.reset();
    return found;
}

void buildIndex(const JsString* string) {
    uint32_t entries = string->length / kJsStringStride + 1;
    uint32_t* index = allocArray<uint32_t>(entries);
    PrStringView text = jsStringView(string);
    uint32_t offset = 0;
    uint16_t unit = 0;
    for (uint32_t i = 0; i < string->length; ++i) {
        if (i % kJsStringStride == 0)
            index[i / kJsStringStride] = offset;
        offset += jsTextUnit(text, offset, &unit);
    }
    if (string->length % kJsStringStride == 0)
        index[string->length / kJsStringStride] = offset;
    string->index = index;
}

// A name's key in the table, which is never 0.
uintptr_t nameKey(uint32_t hash) {
    return uintptr_t(hash) | 1;
}

PrJsOpaqueRoot rootOfHandle(const PrJsHostClass* hostClass, void* handle) {
    if (hostClass->rootFn != nullptr)
        return hostClass->rootFn(handle);
    return {.identity = handle, .kind = hostClass->rootKind};
}

PrJsOpaqueRoot rootOf(const JsWrapperObject* wrapper) {
    return rootOfHandle(wrapper->hostClass, wrapper->handle);
}

void traceHost(const JsWrapperObject* wrapper, JsTracer* tracer) {
    if (wrapper->hostClass->traceFn != nullptr)
        wrapper->hostClass->traceFn(wrapper->handle, reinterpret_cast<PrJsTracer*>(tracer));
}

// Marks what a realm holds: its global object, its intrinsics and the rest. Script writes them without a barrier.
void markRealmFields(JsHeap* heap, JsRealm* realm) {
    JsObject* intrinsics[] = {
        realm->global, realm->globalThisValue(), realm->objectPrototype, realm->functionPrototype,
        realm->arrayPrototype, realm->arrayConstructor, realm->stringPrototype, realm->numberPrototype,
        realm->booleanPrototype,
        realm->throwTypeError, realm->evalFunction, realm->regExpPrototype, realm->regExpConstructor,
        realm->regExpStringIteratorPrototype, realm->datePrototype,
        realm->symbolPrototype, realm->bigIntPrototype, realm->iteratorPrototype, realm->iteratorConstructor,
        realm->disposableStackPrototype, realm->asyncDisposableStackPrototype, realm->iteratorHelperPrototype,
        realm->wrapForValidIteratorPrototype, realm->arrayIteratorPrototype,
        realm->stringIteratorPrototype, realm->mapPrototype, realm->setPrototype, realm->mapIteratorPrototype,
        realm->setIteratorPrototype, realm->arrayIteratorNext, realm->arrayValues,
        realm->generatorFunctionPrototype,
        realm->generatorPrototype, realm->promisePrototype, realm->promiseConstructor,
        realm->asyncFunctionPrototype, realm->asyncIteratorPrototype, realm->asyncGeneratorFunctionPrototype,
        realm->asyncGeneratorPrototype, realm->asyncFromSyncIteratorPrototype, realm->weakMapPrototype,
        realm->weakSetPrototype, realm->weakRefPrototype,
        realm->finalizationRegistryPrototype, realm->arrayBufferPrototype, realm->arrayBufferConstructor,
        realm->sharedArrayBufferPrototype, realm->sharedArrayBufferConstructor,
        realm->typedArrayPrototype, realm->dataViewPrototype, realm->lexicals, realm->classConstructors,
        realm->classPrototypes, realm->classUnscopables, realm->modules, realm->imports,
    };
    for (JsObject* intrinsic : intrinsics)
        jsMarkCell(heap, intrinsic);
    for (uint32_t k = 0; k < countOf(realm->typedArrayPrototypes); ++k) {
        jsMarkCell(heap, realm->typedArrayPrototypes[k]);
        jsMarkCell(heap, realm->typedArrayConstructors[k]);
    }
    for (JsObject* prototype : realm->errorPrototypes)
        jsMarkCell(heap, prototype);
    jsMarkCell(heap, realm->functionCaller);
    jsMarkCell(heap, realm->functionArguments);
    jsMarkValue(heap, realm->regExpLegacy.input);
    jsMarkValue(heap, realm->regExpLegacy.subject);
    for (uint32_t k = 0; k < realm->hostPrototypeObjects.count; ++k) {
        jsMarkCell(heap, realm->hostPrototypeObjects.data[k]);
        jsMarkCell(heap, realm->hostUnforgeables.data[k]);
        jsMarkCell(heap, realm->hostUnforgeableShapes.data[k]);
    }
    for (uint32_t k = 0; k < realm->classes.count; ++k) {
        jsMarkCell(heap, realm->classes.data[k].placeholder);
        jsMarkCell(heap, realm->classes.data[k].desc.namespaceObject);
        for (const JsClassFactory& factory : realm->classes.data[k].factories) {
            jsMarkCell(heap, factory.placeholder);
            jsMarkCell(heap, factory.function);
        }
    }
    for (uint32_t k = 0; k < realm->data.count; ++k) {
        const JsHostData& entry = realm->data.data[k];
        if (entry.trace != nullptr) {
            PrJsTracer tracer = {};
            tracer.heap = heap;
            entry.trace(entry.data, &tracer);
        }
    }
}

// Records a marked JsWeak for the collection's ephemerons and clearing, and marks what it holds strongly.
void markWeak(JsHeap* heap, JsWeak* weak) {
    heap->weakLive.push(weak);
    jsMarkRealm(heap, weak->realm);
    if (weak->weakKind != JsWeakKind_Registry)
        return;
    jsMarkValue(heap, weak->cleanup);
    for (uint32_t i = 0; i < weak->entries.count; ++i)
        jsMarkValue(heap, weak->entries.data[i].value);
}

// Makes a root live, and the roots that it owns, as script's edges would.
void reviveRoot(JsHeap* heap, PrJsOpaqueRoot root) {
    const void* at = root.identity;
    while (at != nullptr && heap->liveRoots.find(uintptr_t(at)) == kArrayMissing) {
        heap->liveRoots.findOrInsert(uintptr_t(at), 1);
        at = root.kind != nullptr && root.kind->ownerFn != nullptr ? root.kind->ownerFn(at) : nullptr;
    }
}

void markValues(JsHeap* heap, const RawArray<PrJsValue>& values) {
    for (uint32_t i = 0; i < values.count; ++i)
        jsMarkValue(heap, values.data[i]);
}

// Marks what an object reaches: its prototype, shape and properties, and what its family holds.
void markObject(JsHeap* heap, JsObject* object) {
    jsMarkCell(heap, object->shape);
    jsMarkCell(heap, object->proto);
    for (uint32_t i = 0; i < object->slotCount; ++i)
        jsMarkValue(heap, object->slots[i]);
    if (const JsPropertyStore* store = object->store) {
        for (uint32_t i = 0; i < store->dictionary.count; ++i) {
            if (store->dictionary.data[i].name == kJsNone)
                continue;
            jsMarkValue(heap, store->dictionary.data[i].value);
            if (jsNameIsSymbol(store->dictionary.data[i].name))
                jsMarkCell(heap, jsNameSymbol(heap, store->dictionary.data[i].name));
        }
        for (uint32_t i = 0; i < store->indexed.count; ++i)
            jsMarkValue(heap, store->indexed.data[i].value);
    }
    JsObjectClass objectClass = object->objectClass;
    if (JsArrayObject::holds(objectClass)) {
        markValues(heap, jsAs<JsArrayObject>(object)->elements);
    } else if (JsFunctionObject::holds(objectClass)) {
        JsFunctionObject* function = jsAs<JsFunctionObject>(object);
        jsMarkRealm(heap, function->realm);
        jsMarkCell(heap, function->code);
        jsMarkCell(heap, function->environment);
        jsMarkCell(heap, function->home);
        markValues(heap, function->elements);
    } else if (JsNativeObject::holds(objectClass)) {
        JsNativeObject* native = jsAs<JsNativeObject>(object);
        jsMarkRealm(heap, native->realm);
        jsMarkCell(heap, native->target);
        jsMarkCell(heap, native->home);
        jsMarkValue(heap, native->primitive);
    } else if (JsBoundObject::holds(objectClass)) {
        JsBoundObject* bound = jsAs<JsBoundObject>(object);
        jsMarkCell(heap, bound->target);
        jsMarkValue(heap, bound->primitive);
        markValues(heap, bound->elements);
    } else if (JsWrapperObject::holds(objectClass)) {
        JsWrapperObject* wrapper = jsAs<JsWrapperObject>(object);
        jsMarkRealm(heap, wrapper->realm);
        markValues(heap, wrapper->elements);
        reviveRoot(heap, rootOf(wrapper));
        JsTracer tracer = {.heap = heap};
        traceHost(wrapper, &tracer);
    } else if (JsInternalObject::holds(objectClass)) {
        JsInternalObject* internal = jsAs<JsInternalObject>(object);
        jsMarkRealm(heap, internal->realm);
        markValues(heap, internal->elements);
        if ((objectClass == JsObjectClass_Map || objectClass == JsObjectClass_Set) && internal->collectionIndex != nullptr)
            jsMarkCell(heap, internal->collectionIndex->first);
        else if (objectClass == JsObjectClass_MapIterator || objectClass == JsObjectClass_SetIterator)
            jsMarkCell(heap, internal->entry);
        jsMarkCell(heap, internal->code);
        jsMarkCell(heap, internal->environment);
        jsMarkCell(heap, internal->target);
        // A write through a mapped element (jsFindOwn) remembers the arguments object, not the environment, so the
        // object marks what the mapped slots hold.
        if (objectClass == JsObjectClass_MappedArguments) {
            for (uint32_t k = 0; k < internal->elements.count; ++k) {
                PrJsValue slot = internal->elements.data[k];
                if (jsIsNumber(slot))
                    jsMarkValue(heap, internal->environment->variables.data[uint32_t(jsNumberOf(slot))]);
            }
        }
        jsMarkCell(heap, internal->home);
        jsMarkValue(heap, internal->primitive);
        if (objectClass == JsObjectClass_Module)
            jsModuleMark(heap, internal);
    }
}

void markChildren(JsHeap* heap, JsCell* cell) {
    switch (cell->kind) {
        case JsCellKind_String: {
            const JsString* string = static_cast<JsString*>(cell);
            if (string->form == JsStringForm_Rope) {
                const JsRope* rope = jsStringRope(string);
                jsMarkCell(heap, const_cast<JsString*>(rope->left));
                jsMarkCell(heap, const_cast<JsString*>(rope->right));
            }
            break;
        }
        case JsCellKind_Accessor: {
            JsAccessor* accessor = static_cast<JsAccessor*>(cell);
            jsMarkValue(heap, accessor->getter);
            jsMarkValue(heap, accessor->setter);
            break;
        }
        case JsCellKind_Symbol:
            jsMarkCell(heap, static_cast<JsSymbol*>(cell)->description);
            break;
        case JsCellKind_Shape: {
            JsShape* shape = static_cast<JsShape*>(cell);
            jsMarkCell(heap, shape->parent);
            // A property keyed by a symbol keeps the symbol, so that its name names no other.
            if (shape->name != kJsNone && jsNameIsSymbol(shape->name))
                jsMarkCell(heap, jsNameSymbol(heap, shape->name));
            if (shape->transitions.count != 0)
                heap->transitionParents.push(shape);
            break;
        }
        case JsCellKind_Environment: {
            JsEnvironment* environment = static_cast<JsEnvironment*>(cell);
            jsMarkCell(heap, environment->parent);
            for (uint32_t i = 0; i < environment->variables.count; ++i)
                jsMarkValue(heap, environment->variables.data[i]);
            break;
        }
        case JsCellKind_Code: {
            JsCode* code = static_cast<JsCode*>(cell);
            for (uint32_t i = 0; i < code->constants.count; ++i)
                jsMarkValue(heap, code->constants.data[i]);
            for (uint32_t i = 0; i < code->functions.count; ++i)
                jsMarkCell(heap, code->functions.data[i]);
            jsMarkCell(heap, code->source);
            jsMarkCell(heap, code->text);
            jsMarkCell(heap, code->module);
            break;
        }
        case JsCellKind_Object:
            markObject(heap, static_cast<JsObject*>(cell));
            break;
        case JsCellKind_Weak:
            markWeak(heap, static_cast<JsWeak*>(cell));
            break;
        case JsCellKind_Entry: {
            JsEntry* entry = static_cast<JsEntry*>(cell);
            jsMarkValue(heap, entry->key);
            jsMarkValue(heap, entry->value);
            jsMarkCell(heap, entry->next);
            break;
        }
        case JsCellKind_Host: {
            JsHostCell* host = static_cast<JsHostCell*>(cell);
            PrJsTracer tracer = {};
            tracer.heap = heap;
            host->cellClass->traceFn(jsHostCellBytes(host), &tracer);
            break;
        }
        default:
            break;
    }
}

// Marks the values of weak maps that wait for `key`, which is marked, and forgets them.
void releaseEphemerons(JsHeap* heap, JsCell* key) {
    uint32_t found = heap->ephemeronWaiting.find(uintptr_t(key));
    if (found == kArrayMissing)
        return;
    for (uint32_t at = heap->ephemeronWaiting.values.data[found]; at != kJsNone; at =
            heap->ephemeronValues.data[at].next)
        jsMarkValue(heap, heap->ephemeronValues.data[at].value);
    heap->ephemeronWaiting.remove(uintptr_t(key));
    ++heap->ephemeronsReleased;
}

void drain(JsHeap* heap) {
    while (heap->markStack.count != 0) {
        JsCell* cell = heap->markStack.last();
        heap->markStack.pop();
        if (cell->kind == JsCellKind_Object)
            ++heap->stats.marked;
        if (!cell->old)
            cell->old = true;
#if PR_ASSERTIONS
        heap->tracing = cell;
#endif
        markChildren(heap, cell);
        if (cell->ephemeronKey && heap->ephemeronWaiting.count != 0)
            releaseEphemerons(heap, cell);
    }
#if PR_ASSERTIONS
    heap->tracing = nullptr;
#endif
}

// Traces at most `budget` cells from the mark stack, in a step of a marking that script runs between: a traced cell is
// old, as drain makes it, so that the write barrier records a write to it, which the final step traces again. Returns
// true if the stack is empty.
bool drainSome(JsHeap* heap, uint32_t budget) {
    for (; heap->markStack.count != 0 && budget != 0; --budget) {
        JsCell* cell = heap->markStack.last();
        heap->markStack.pop();
        if (cell->kind == JsCellKind_Object)
            ++heap->stats.marked;
        if (!cell->old)
            cell->old = true;
#if PR_ASSERTIONS
        heap->tracing = cell;
#endif
        markChildren(heap, cell);
    }
#if PR_ASSERTIONS
    heap->tracing = nullptr;
#endif
    return heap->markStack.count == 0;
}

// Returns true if the wrapper holds state that a new wrapper would lack: a property, an internal value, a value in a
// slot, a prototype that script gave it, or an identity that a weak collection or reference observes.
bool hasState(JsHeap* heap, const JsWrapperObject* wrapper) {
    // The properties that a wrapper took from its class's Instance members are none of its state: no script changes
    // them, and a new wrapper takes the same.
    bool ownProperties = wrapper->slotCount != 0 &&
        (wrapper->realm == nullptr || wrapper->shape != jsHostUnforgeableShape(wrapper->realm, wrapper->hostClass));
    if (ownProperties || jsObjectDictionary(wrapper).count != 0 || jsObjectIndexed(wrapper).count != 0 ||
            wrapper->elements.count != 0 || !wrapper->extensible || wrapper->weaklyHeld)
        return true;
    if (wrapper->realm != nullptr && wrapper->proto != jsHostPrototype(wrapper->realm, wrapper->hostClass))
        return true;
    JsTracer tracer = {.heap = heap, .counting = true};
    traceHost(wrapper, &tracer);
    return tracer.count != 0;
}

// Returns true if a wrapper from the `first` of the heap's wrappers on is unmarked and has state, which only its root
// can keep alive. Without one, what roots live matters to no wrapper, and a collection need not find out.
bool hasStatefulCandidate(JsHeap* heap, uint32_t first) {
    for (uint32_t i = first; i < heap->wrapperCells.count; ++i) {
        const JsWrapperObject* wrapper = heap->wrapperCells.data[i];
        if (!jsCellIsMarked(wrapper) && hasState(heap, wrapper))
            return true;
    }
    return false;
}

// Keeps alive each wrapper with state, from the `first` of the heap's wrappers on, whose root is alive, until no more
// are: a wrapper that this marks reaches more objects, and so maybe more roots. Returns true if it marked any. The
// wrappers before `first` are marked: a minor collection keeps every old one.
bool markStatefulWrappers(JsHeap* heap, uint32_t first) {
    bool markedAny = false;
    RawArray<JsWrapperObject*> candidates{};
    for (uint32_t i = first; i < heap->wrapperCells.count; ++i) {
        JsWrapperObject* wrapper = heap->wrapperCells.data[i];
        if (!jsCellIsMarked(wrapper) && hasState(heap, wrapper))
            candidates.push(wrapper);
    }
    if (candidates.count == 0)
        return false;
    // The number of wrappers of each root, which a root's heldFn is told, counted once one asks.
    JsHashTable wrappersOfRoot = {};
    bool counted = false;
    // Whether something besides the heap holds each root, on this pass: 1 if not, 2 if so. An answer may change as more
    // roots come alive.
    JsHashTable held = {};
    bool changed = true;
    while (changed) {
        changed = false;
        held.clear();
        for (uint32_t i = 0; i < candidates.count; ++i) {
            JsWrapperObject* wrapper = candidates.data[i];
            if (jsCellIsMarked(wrapper))
                continue;
            PrJsOpaqueRoot opaque = rootOf(wrapper);
            uintptr_t root = uintptr_t(opaque.identity);
            bool alive = heap->liveRoots.find(root) != kArrayMissing;
            if (!alive && opaque.kind != nullptr && opaque.kind->heldFn != nullptr) {
                uint32_t* answer = held.findOrInsert(root, 0);
                if (*answer == 0) {
                    if (!counted) {
                        for (uint32_t k = 0; k < heap->wrapperCells.count; ++k)
                            ++*wrappersOfRoot.findOrInsert(uintptr_t(rootOf(heap->wrapperCells.data[k]).identity), 0);
                        counted = true;
                    }
                    uint32_t count = wrappersOfRoot.values.data[wrappersOfRoot.find(root)];
                    *answer = opaque.kind->heldFn(opaque.identity, count, reinterpret_cast<const PrJsHeap*>(heap)) ? 2 : 1;
                }
                alive = *answer == 2;
            }
            if (alive) {
                reviveRoot(heap, opaque);
#if PR_ASSERTIONS
                heap->tracing = wrapper;
#endif
                jsMarkCell(heap, wrapper);
                drain(heap);
                changed = true;
                markedAny = true;
            }
        }
    }
    held.reset();
    candidates.reset();
    wrappersOfRoot.reset();
    return markedAny;
}

// Marks the values of the weak maps whose keys are marked, ephemerons. Returns true if it marked any. A value whose key
// is unmarked waits for it, and draining marks it once the key is marked, so that one pass marks every ephemeron that
// the weak maps reach, in whatever order their entries are.
bool markEphemerons(JsHeap* heap) {
    bool markedAny = false;
    heap->ephemeronsReleased = 0;
    // Draining may mark more JsWeak cells, which the loop reaches.
    for (uint32_t i = 0; i < heap->weakLive.count; ++i) {
        JsWeak* weak = heap->weakLive.data[i];
        if (weak->weakKind != JsWeakKind_Map)
            continue;
        for (uint32_t k = 0; k < weak->entries.count; ++k) {
            const JsWeakEntry& entry = weak->entries.data[k];
            JsCell* value = jsCellOf(entry.value);
            if (entry.key == nullptr || value == nullptr || jsCellIsMarked(value))
                continue;
            if (!jsCellIsMarked(entry.key)) {
                uint32_t* first = heap->ephemeronWaiting.findOrInsert(uintptr_t(entry.key), kJsNone);
                uint32_t at = heap->ephemeronValues.count;
                heap->ephemeronValues.push({.value = entry.value, .next = *first});
                *first = at;
                continue;
            }
#if PR_ASSERTIONS
            heap->tracing = weak;
#endif
            jsMarkCell(heap, value);
            drain(heap);
            markedAny = true;
        }
    }
    // The values whose keys stay unmarked wait no longer: the next pass, after other marking, looks again.
    heap->ephemeronWaiting.clear();
    heap->ephemeronValues.clear();
    return markedAny || heap->ephemeronsReleased != 0;
}

// Queues the job that gives a registry's callback the held values of its targets that died, once per batch of them.
void queueCleanup(JsHeap* heap, JsWeak* registry) {
    if (registry->cleanupQueued || heap->registryCleanup == nullptr || registry->realm == nullptr)
        return;
    registry->cleanupQueued = true;
    jsEnqueueJob(heap, {
        .realm = registry->realm,
        .fn = heap->registryCleanup,
        .values = {jsCellValue(registry), kJsUndefined},
        .kind = PrJsJobKind_FinalizationRegistryCleanup,
    });
}

// Removes the entries of keys that died from the marked JsWeak cells, before the sweep frees the keys. A registry's
// cells whose targets died stay, empty, for its cleanup.
void clearWeak(JsHeap* heap) {
    for (uint32_t i = 0; i < heap->weakLive.count; ++i) {
        JsWeak* weak = heap->weakLive.data[i];
        uint32_t kept = 0;
        for (uint32_t k = 0; k < weak->entries.count; ++k) {
            JsWeakEntry entry = weak->entries.data[k];
            if (entry.token != nullptr && !jsCellIsMarked(entry.token))
                entry.token = nullptr;
            bool alive = entry.key != nullptr && jsCellIsMarked(entry.key);
            if (!alive && entry.key != nullptr && weak->weakKind == JsWeakKind_Registry)
                ++weak->emptyCells;
            // A WeakRef's one entry and a registry's cells stay, empty, and a map's and a set's go.
            if (alive || weak->weakKind == JsWeakKind_Ref || weak->weakKind == JsWeakKind_Registry) {
                if (!alive)
                    entry.key = nullptr;
                weak->entries.data[kept++] = entry;
            }
        }
        bool removed = kept != weak->entries.count;
        weak->entries.count = kept;
        // The entries that stay moved, and a registry's tokens that died left their entries.
        if (weak->weakKind == JsWeakKind_Registry) {
            jsRegistryRelinkTokens(weak);
        } else if (removed && weak->weakKind != JsWeakKind_Ref) {
            weak->index.clear();
            for (uint32_t k = 0; k < weak->entries.count; ++k)
                *weak->index.findOrInsert(uintptr_t(weak->entries.data[k].key), 0) = k;
        }
        if (weak->weakKind == JsWeakKind_Registry && weak->emptyCells != 0)
            queueCleanup(heap, weak);
    }
    heap->weakLive.clear();
}

// Removes the transitions to shapes that died from the marked shapes that have transitions, before the sweep frees
// them, so that no lookup finds a freed shape.
void clearTransitions(JsHeap* heap) {
    for (uint32_t i = 0; i < heap->transitionParents.count; ++i) {
        JsShape* shape = heap->transitionParents.data[i];
        uint32_t kept = 0;
        for (uint32_t k = 0; k < shape->transitions.count; ++k) {
            if (jsCellIsMarked(shape->transitions.data[k].shape))
                shape->transitions.data[kept++] = shape->transitions.data[k];
        }
        if (kept != shape->transitions.count) {
            shape->transitions.count = kept;
            jsShapeIndexTransitions(shape);
        }
    }
    heap->transitionParents.clear();
}

// Releases what an object owns: its properties' storage and what its family holds, and a wrapper's handle. Returns true
// if a dead cell owns nothing to release, so that the sweep frees it without its finalizer: a plain object whose slots
// are in its cell and that has no store, a string whose text is in its cell, an accessor or an entry.
PR_FORCE_INLINE bool ownsNothing(const JsCell* cell) {
    switch (cell->kind) {
        case JsCellKind_Object: {
            const JsObject* object = static_cast<const JsObject*>(cell);
            return object->objectClass == JsObjectClass_Plain && !object->slotsApart && object->store == nullptr;
        }
        case JsCellKind_String: {
            const JsString* string = static_cast<const JsString*>(cell);
            return string->form != JsStringForm_Flattened && string->index == nullptr;
        }
        case JsCellKind_Accessor:
        case JsCellKind_Entry:
        case JsCellKind_BigInt:
            return true;
        case JsCellKind_Host:
            return static_cast<const JsHostCell*>(cell)->cellClass->finalizeFn == nullptr;
        default:
            return false;
    }
}

void finalizeObject(JsHeap* heap, JsObject* object, bool collected) {
    JsObjectClass objectClass = object->objectClass;
    // Whether a wrapper held state, which its host class is told, is a question of its properties, so it is asked
    // before they are freed.
    bool stateful = false;
    if (collected && JsWrapperObject::holds(objectClass)) {
        JsWrapperObject* wrapper = jsAs<JsWrapperObject>(object);
        stateful = wrapper->hostClass->freedFn != nullptr && hasState(heap, wrapper);
    }
    jsObjectFreeSlots(object);
    jsObjectFreeStore(object);
    if (JsArrayObject::holds(objectClass)) {
        jsAs<JsArrayObject>(object)->elements.reset();
    } else if (JsFunctionObject::holds(objectClass)) {
        jsAs<JsFunctionObject>(object)->elements.reset();
    } else if (JsBoundObject::holds(objectClass)) {
        jsAs<JsBoundObject>(object)->elements.reset();
    } else if (JsWrapperObject::holds(objectClass)) {
        JsWrapperObject* wrapper = jsAs<JsWrapperObject>(object);
        const PrJsHostClass* hostClass = wrapper->hostClass;
        if (hostClass->wrapperSlotFn != nullptr)
            *hostClass->wrapperSlotFn(wrapper->handle) = nullptr;
        else
            heap->wrappers.remove(uintptr_t(wrapper->handle));
        if (hostClass->freedFn != nullptr)
            hostClass->freedFn(wrapper->handle, stateful);
        hostClass->releaseFn(wrapper->handle);
        wrapper->elements.reset();
    } else if (JsInternalObject::holds(objectClass)) {
        JsInternalObject* internal = jsAs<JsInternalObject>(object);
        prRegexRelease(internal->regex);
        if (objectClass == JsObjectClass_ArrayBuffer && internal->arrayBuffer != nullptr) {
            // The host frees the bytes of a buffer that has a detach key.
            if (internal->arrayBuffer->detachKey == nullptr)
                prMemoryFree(internal->arrayBuffer->data);
            jsHeapAdjustExternal(heap, -int64_t(internal->arrayBuffer->accounted));
            prMemoryFree(internal->arrayBuffer);
        } else if (objectClass == JsObjectClass_TypedArray || objectClass == JsObjectClass_DataView) {
            prMemoryFree(internal->view);
        } else if (objectClass == JsObjectClass_Map || objectClass == JsObjectClass_Set) {
            jsCollectionFinalize(internal);
        } else if (objectClass == JsObjectClass_Module) {
            jsModuleFinalize(internal);
        }
        internal->elements.reset();
    }
    --heap->objectCount;
}

// Releases what a cell owns, before its memory is freed or reused. `collected` is true for a cell that a collection
// found dead, and false as the heap is destroyed.
void finalizeCell(JsHeap* heap, JsCell* cell, bool collected) {
    switch (cell->kind) {
        case JsCellKind_String: {
            JsString* string = static_cast<JsString*>(cell);
            prMemoryFree(string->index);
            if (string->form == JsStringForm_Flattened)
                prMemoryFree(*reinterpret_cast<char**>(string + 1));
            break;
        }
        case JsCellKind_Object:
            finalizeObject(heap, static_cast<JsObject*>(cell), collected);
            break;
        case JsCellKind_Shape: {
            JsShape* shape = static_cast<JsShape*>(cell);
            shape->transitions.reset();
            if (shape->transitionIndex != nullptr) {
                shape->transitionIndex->reset();
                prMemoryFree(shape->transitionIndex);
            }
            jsShapeDropTable(shape);
            break;
        }
        case JsCellKind_Symbol: {
            uint32_t id = static_cast<JsSymbol*>(cell)->id;
            heap->symbols.data[id] = nullptr;
            heap->freeSymbols.push(id);
            break;
        }
        case JsCellKind_Environment:
            static_cast<JsEnvironment*>(cell)->variables.reset();
            break;
        case JsCellKind_Weak: {
            JsWeak* weak = static_cast<JsWeak*>(cell);
            weak->entries.reset();
            weak->index.reset();
            break;
        }
        case JsCellKind_Code: {
            JsCode* code = static_cast<JsCode*>(cell);
            code->instructions.reset();
            code->constants.reset();
            for (PrRegex* regex : code->regexes)
                prRegexRelease(regex);
            code->regexes.reset();
            code->functions.reset();
            code->handlers.reset();
            code->lines.reset();
            code->callees.reset();
            code->evalSites.reset();
            code->evalScopes.reset();
            code->evalBindings.reset();
            code->mappedArguments.reset();
            code->caches.reset();
            code->storeCaches.reset();
            code->globalCaches.reset();
            break;
        }
        case JsCellKind_Host: {
            JsHostCell* host = static_cast<JsHostCell*>(cell);
            if (host->cellClass->finalizeFn != nullptr)
                host->cellClass->finalizeFn(jsHostCellBytes(host));
            break;
        }
        default:
            break;
    }
    --heap->cellCount;
}

// Frees a large cell's memory, which the heap no longer counts.
void freeLarge(JsCell* cell) {
    JsLargeHeader* header = jsLargeHeaderOf(cell);
    jsHeapAdjustExternal(header->heap, -int64_t(header->size));
    prMemoryFree(header);
}

// Sweeps a page that a full collection left: finalizes each cell that the collection did not mark, and links the page's
// free cells ahead of its class's free list. A page that holds no live cell is kept empty, for any class.
void sweepPage(JsHeap* heap, JsPage* page) {
    JsFreeCell* free = nullptr;
    JsFreeCell** tail = &free;
    bool live = false;
    for (uint32_t i = 0; i < page->count; ++i) {
        JsCell* cell = pageCell(page, i);
        if (cell->kind == JsCellKind_Free) {
            JsFreeCell* link = static_cast<JsFreeCell*>(cell);
            *tail = link;
            tail = &link->nextFree;
            continue;
        }
        if (jsCellIsMarked(cell)) {
            live = true;
            continue;
        }
        if (cell->kind == JsCellKind_Object)
            ++heap->stats.freed;
        ++heap->sweptCells;
        if (ownsNothing(cell)) {
            --heap->cellCount;
            if (cell->kind == JsCellKind_Object)
                --heap->objectCount;
        } else {
            finalizeCell(heap, cell, true);
        }
        linkFree(cell, page->cellSize, tail);
    }
    if (!live) {
        keepEmpty(heap, page);
        return;
    }
    // A cell that was free already keeps the link it had, which the last one's must not.
    *tail = nullptr;
    page->free = free;
    page->state = free != nullptr ? JsPageState_Available : JsPageState_Full;
}

// Sweeps at most `count` of the pages that the sweep has yet to reach.
void sweepPages(JsHeap* heap, uint32_t count) {
    for (uint32_t c = 0; c < kJsSizeClassCount && count != 0; ++c) {
        RawArray<JsPage*>& unswept = heap->unswept[c];
        for (; unswept.count != 0 && count != 0; --count) {
            JsPage* page = unswept.last();
            unswept.pop();
            --heap->unsweptCount;
            sweepPage(heap, page);
            if (page->state == JsPageState_Available)
                heap->available[c].push(page);
        }
    }
}

// Takes a cell for a size class whose current page has none left: the class's next page with free cells becomes
// current, one that the sweep has yet to reach, which allocation sweeps, or else one that is available, or else a new
// page.
PR_NOINLINE JsCell* allocateSlow(JsHeap* heap, uint32_t sizeClass) {
    giveBack(heap, sizeClass);
    JsPage* page = nullptr;
    RawArray<JsPage*>& unswept = heap->unswept[sizeClass];
    while (page == nullptr && unswept.count != 0) {
        JsPage* next = unswept.last();
        unswept.pop();
        --heap->unsweptCount;
        sweepPage(heap, next);
        if (next->state == JsPageState_Available)
            page = next;
    }
    RawArray<JsPage*>& available = heap->available[sizeClass];
    // A listed page that changed state since, or that emptied and was taken again for another class, is passed over.
    while (page == nullptr && available.count != 0) {
        JsPage* next = available.last();
        available.pop();
        if (next->state == JsPageState_Available && next->sizeClass == sizeClass)
            page = next;
    }
    if (page != nullptr)
        makeCurrent(heap, page);
    else
        addPage(heap, sizeClass);
    JsAllocator& allocator = heap->allocators[sizeClass];
    JsPage* current = allocator.page;
    if (!current->young) {
        current->young = true;
        heap->youngPages.push(current);
    }
    if (allocator.free != nullptr) {
        JsFreeCell* cell = allocator.free;
        allocator.free = cell->nextFree;
        return cell;
    }
    JsCell* cell = reinterpret_cast<JsCell*>(allocator.bump);
    allocator.bump += current->cellSize;
    return cell;
}

// Finalizes a dead cell of a page now, rather than when the sweep reaches it, and leaves it free for the sweep to link:
// a wrapper, which its host finds by its handle until it is finalized.
void retire(JsHeap* heap, JsCell* cell) {
    PR_ASSERT(!cell->large);
    if (cell->kind == JsCellKind_Object)
        ++heap->stats.freed;
    ++heap->sweptCells;
    finalizeCell(heap, cell, true);
    cell->kind = JsCellKind_Free;
    prMemPoison(reinterpret_cast<uint8_t*>(cell) + kFreeHeader, jsPageOf(cell)->cellSize - kFreeHeader);
}

// Ends a collection's marking with its sweep to come, `full` or of the young cells: the large cells are swept at once,
// and the pages wait for the sweep, every page or those that were current since the last collection, which makes their
// free cells again. The current pages were given back before.
void deferSweep(JsHeap* heap, bool full) {
    heap->sweeping = true;
    heap->sweepingMinor = !full;
    if (full) {
        releaseIdle(heap);
        jsValueStackTrim(&heap->stack);
        for (RawArray<JsPage*>& available : heap->available)
            available.clear();
    }
    const RawArray<JsPage*>& pages = full ? heap->pages : heap->youngPages;
    for (uint32_t p = 0; p < pages.count; ++p) {
        JsPage* page = pages.data[p];
        page->free = nullptr;
        page->state = JsPageState_Unswept;
        heap->unswept[page->sizeClass].push(page);
    }
    heap->unsweptCount += pages.count;

    uint32_t first = full ? 0 : heap->largeOld;
    uint32_t keptLarge = first;
    for (uint32_t i = first; i < heap->largeCells.count; ++i) {
        JsCell* cell = heap->largeCells.data[i];
        if (jsLargeHeaderOf(cell)->marked) {
            heap->largeCells.data[keptLarge++] = cell;
            continue;
        }
        if (cell->kind == JsCellKind_Object)
            ++heap->stats.freed;
        ++heap->sweptCells;
        finalizeCell(heap, cell, true);
        freeLarge(cell);
    }
    heap->largeCells.count = keptLarge;
}

// Forgets the cells that the barriers remembered, as a collection's marking made each cell that lives old. It runs
// before the sweep, which frees the large cells that died, remembered ones among them.
void forgetRemembered(JsHeap* heap) {
    for (uint32_t i = 0; i < heap->remembered.count; ++i)
        heap->remembered.data[i]->remembered = false;
    heap->remembered.clear();
    heap->rememberedValues.clear();
}

// Ends a collection's generation, whose marking made each cell that lives old: no page holds a young cell.
void settle(JsHeap* heap) {
    for (uint32_t p = 0; p < heap->youngPages.count; ++p)
        heap->youngPages.data[p]->young = false;
    heap->youngPages.clear();
    heap->largeOld = heap->largeCells.count;
}

// The name whose text is `text`, which is in a string's form, made and kept by the heap if it is new.
uint32_t nameOfText(JsHeap* heap, PrStringView text, uint32_t length, uint32_t hash) {
    uintptr_t key = nameKey(hash);
    uint32_t found = heap->nameTable.find(key);
    uint32_t first = found != kArrayMissing ? heap->nameTable.values.data[found] : kJsNone;
    for (uint32_t i = first; i != kJsNone; i = heap->nameChains.data[i]) {
        const JsString* name = heap->names.data[i];
        if (name->size == text.size && name->hash == hash &&
                (text.size == 0 || prMemEquals(jsStringBytes(name), text.data, text.size)))
            return i;
    }
    // A name is its own string, which the heap keeps.
    JsString* name = stringOfText(heap, text, length);
    name->atom = heap->names.count;
    heap->names.push(name);
    heap->nameChains.push(first);
    *heap->nameTable.findOrInsert(key, name->atom) = name->atom;
    return name->atom;
}

// Marks the realms of the script that runs: each execution's, from the innermost out through the calls that began them,
// those of script and those of natives.
void markRunningRealms(JsHeap* heap) {
    JsExecution* execution = heap->entered;
    if (execution != nullptr && heap->activationCount != 0) {
        JsExecution* top = &heap->activations[heap->activationCount - 1].execution;
        if (top->root == execution)
            execution = top;
    }
    while (execution != nullptr) {
        jsMarkRealm(heap, execution->realm);
        execution = execution->activation != nullptr ? execution->activation->caller : execution->parent;
    }
    jsMarkRealm(heap, heap->scriptRealm);
    jsMarkRealm(heap, heap->entryRealm);
}

// Marks what the heap holds for script from outside its cells: the scopes from `scopeFrom`, the roots, the registers,
// the names, the realms that the host holds or that run, the queued jobs and their realms, and the rest.
void markRoots(JsHeap* heap, uint32_t scopeFrom) {
    heap->rootsScanned = heap->scope.count - scopeFrom + heap->roots.count + heap->stack.count + heap->names.count;
    for (uint32_t i = scopeFrom; i < heap->scope.count; ++i)
        jsMarkCell(heap, heap->scope.data[i]);
    for (uint32_t i = 0; i < heap->roots.count; ++i)
        jsMarkValue(heap, heap->roots.data[i]->value);
    for (uint32_t i = 0; i < heap->stack.count; ++i)
        jsMarkValue(heap, heap->stack.data[i]);
    for (uint32_t i = 0; i < heap->names.count; ++i)
        jsMarkCell(heap, heap->names.data[i]);
    for (uint32_t i = 0; i < heap->realms.count; ++i) {
        if (heap->realms.data[i]->holds != 0)
            jsMarkRealm(heap, heap->realms.data[i]);
    }
    markRunningRealms(heap);
    jsMarkCell(heap, heap->emptyShape);
    jsMarkCell(heap, heap->stackName);
    jsMarkCell(heap, heap->locationName);
    for (JsSymbol* symbol : heap->wellKnown)
        jsMarkCell(heap, symbol);
    jsMarkCell(heap, heap->symbolRegistry);
    for (const JsNumberString& entry : heap->numberStrings)
        jsMarkCell(heap, entry.string);
    jsMarkValue(heap, heap->exception);
    for (uint32_t i = 0; i < heap->data.count; ++i) {
        const JsHostData& entry = heap->data.data[i];
        if (entry.trace != nullptr) {
            PrJsTracer tracer = {};
            tracer.heap = heap;
            entry.trace(entry.data, &tracer);
        }
    }
    if (heap->pendingStack != nullptr)
        jsMarkCell(heap, heap->pendingStack);
    for (uint32_t i = 0; i < heap->kept.count; ++i)
        jsMarkCell(heap, heap->kept.data[i]);
    for (uint32_t i = 0; i < heap->asyncWaiters.count; ++i) {
        jsMarkCell(heap, heap->asyncWaiters.data[i].buffer);
        jsMarkCell(heap, heap->asyncWaiters.data[i].promise);
        jsMarkRealm(heap, heap->asyncWaiters.data[i].realm);
    }
    for (const JsJob* job = heap->jobsFirst; job != nullptr; job = job->next) {
        jsMarkRealm(heap, job->realm);
        for (PrJsValue value : job->values)
            jsMarkValue(heap, value);
    }
}

// Clears every mark, for a full collection, or for a check of a minor one.
void clearMarks(JsHeap* heap) {
    ++heap->realmEpoch;
    for (uint32_t p = 0; p < heap->pages.count; ++p)
        prMemZero(heap->pages.data[p]->marks, sizeof(heap->pages.data[p]->marks));
    for (uint32_t i = 0; i < heap->largeCells.count; ++i)
        jsLargeHeaderOf(heap->largeCells.data[i])->marked = false;
}

// Makes the roots of the old wrappers live, for a minor collection, which keeps every old cell, with the roots that
// their hosts report as they trace (prJsTracerVisitHandle): a young wrapper with state then lives as it would in a full
// collection, by its root, which an old wrapper or the host holds.
void reviveOldRoots(JsHeap* heap) {
    JsTracer tracer = {.heap = heap};
    for (uint32_t i = 0; i < heap->wrappersOld; ++i) {
        const JsWrapperObject* wrapper = heap->wrapperCells.data[i];
        reviveRoot(heap, rootOf(wrapper));
        traceHost(wrapper, &tracer);
    }
    drain(heap);
}

// Marks the values that hosts stored since the last step of an incremental marking (prJsSlotSet), and traces again the
// cells that script wrote (jsWriteBarrier) that marking traced: one that it has not reached is not, as it may be dead.
// Each step does so, so that the final one has only what came after the step before it, and a cell that is written
// again is remembered again.
void retrace(JsHeap* heap) {
    for (uint32_t i = 0; i < heap->rememberedValues.count; ++i)
        jsMarkCell(heap, heap->rememberedValues.data[i]);
    heap->rememberedValues.clear();
    for (uint32_t i = 0; i < heap->remembered.count; ++i) {
        JsCell* cell = heap->remembered.data[i];
        cell->remembered = false;
        if (jsCellIsMarked(cell))
            heap->markStack.push(cell);
    }
    heap->remembered.clear();
}

// The final step of an incremental marking, with script stopped, which marks what script changed since the marking
// started: the roots again, the cells written since (jsWriteBarrier) and the values that hosts stored (prJsSlotSet),
// and what the marked wrappers' hosts report now, with the roots that they live by. Then the wrappers and ephemerons
// are marked as a full collection marks them.
void remark(JsHeap* heap) {
    markRoots(heap, 0);
    // Script may have written what a realm that the marking reached holds since.
    for (uint32_t i = 0; i < heap->realms.count; ++i) {
        if (heap->realms.data[i]->markEpoch == heap->realmEpoch)
            markRealmFields(heap, heap->realms.data[i]);
    }
    retrace(heap);
    drain(heap);
    bool stateful = hasStatefulCandidate(heap, 0);
    if (stateful) {
        JsTracer tracer = {.heap = heap};
        for (uint32_t i = 0; i < heap->wrapperCells.count; ++i) {
            const JsWrapperObject* wrapper = heap->wrapperCells.data[i];
            if (jsCellIsMarked(wrapper)) {
                reviveRoot(heap, rootOf(wrapper));
                traceHost(wrapper, &tracer);
            }
        }
        drain(heap);
    }
    for (;;) {
        bool marked = stateful && markStatefulWrappers(heap, 0);
        marked = markEphemerons(heap) || marked;
        if (!marked)
            break;
    }
    // A weak collection that a step traced and script wrote since is traced again, and listed again: it is listed once.
    JsHashTable listed = {};
    uint32_t kept = 0;
    for (uint32_t i = 0; i < heap->weakLive.count; ++i) {
        JsWeak* weak = heap->weakLive.data[i];
        if (listed.find(uintptr_t(weak)) != kArrayMissing)
            continue;
        listed.findOrInsert(uintptr_t(weak), 0);
        heap->weakLive.data[kept++] = weak;
    }
    heap->weakLive.count = kept;
    listed.reset();
}

// Marks what a full collection marks: the roots, and what they reach, with the wrappers whose roots live and the values
// of the ephemerons whose keys do.
void markFull(JsHeap* heap) {
    markRoots(heap, 0);
    drain(heap);
    // A stateful wrapper reaches the keys of ephemerons, and an ephemeron's value reaches wrappers and their roots.
    for (;;) {
        bool marked = markStatefulWrappers(heap, 0);
        marked = markEphemerons(heap) || marked;
        if (!marked)
            break;
    }
}

#if PR_ASSERTIONS
bool verifyMarked(const JsVerify* verify, const JsCell* cell) {
    if (cell->large)
        return verify->large.find(uintptr_t(cell)) != kArrayMissing;
    uint32_t found = verify->pages.find(uintptr_t(jsPageOf(cell)));
    size_t bit = jsMarkBit(cell);
    return ((verify->words.data[verify->pages.values.data[found] + bit / 64] >> (bit % 64)) & 1) != 0;
}

// The name of what a cell is, for a check's report.
PrStringView cellName(const JsCell* PR_NULLABLE cell) {
    if (cell == nullptr)
        return "a root";
    static const PrStringView kinds[] = {
        "a free cell", "a string", "an object", "a shape", "an environment", "code",
        "an accessor", "a symbol", "a weak collection", "a collection's entry", "a BigInt", "a host's cell",
    };
    static_assert(countOf(kinds) == JsCellKind_Host + 1, "each kind of cell has a name");
    return kinds[cell->kind];
}

// Fails, naming the cell that a minor collection missed and the cell that reaches it, whose write is missing its
// barrier. The message is the failure's own, so that it shows wherever an assertion's does.
PR_NORETURN void reportMissed(const JsHeap* heap, const JsCell* cell) {
    PrRawString text = prRawStringCopy(heap->verify->checked);
    prRawStringAppend(&text, " missed ");
    prRawStringAppend(&text, cellName(cell));
    prRawStringAppend(&text, heap->tracing == cell ? ", a wrapper with state that the full mark keeps by its root: " :
        ", which ");
    prRawStringAppend(&text, cellName(heap->tracing));
    if (heap->tracing != nullptr && heap->tracing->kind == JsCellKind_Object) {
        char digits[kPrU64TextMaxBytes];
        uint64_t objectClass = static_cast<const JsObject*>(heap->tracing)->objectClass;
        prRawStringAppend(&text, " of class ");
        prRawStringAppend(&text, {digits, prU64FormatDecimal(objectClass, digits)});
    }
    prRawStringAppend(&text, heap->tracing == cell ? "" : " reaches: a write barrier is missing");
    static char message[256];
    PrStringView view = prRawStringView(&text);
    size_t size = view.size < sizeof(message) - 1 ? view.size : sizeof(message) - 1;
    prMemCopy(message, view.data, size);
    message[size] = 0;
    prRawStringReset(&text);
    static PrFailSite site = {};
    site = {.message = message, .file = __FILE__, .line = uint32_t(__LINE__)};
    prFail(&site);
}

// Checks the marks of a minor collection or of an incremental marking, `checked`, against a full mark from the same
// roots, which reports a cell that the full mark reaches and the marks under check miss, and then puts them back.
void verifyMarks(JsHeap* heap, PrStringView checked) {
    JsVerify verify = {.checked = checked};
    for (uint32_t p = 0; p < heap->pages.count; ++p) {
        const JsPage* page = heap->pages.data[p];
        *verify.pages.findOrInsert(uintptr_t(page), 0) = verify.words.count;
        for (uint64_t word : page->marks)
            verify.words.push(word);
    }
    for (uint32_t i = 0; i < heap->largeCells.count; ++i) {
        if (jsLargeHeaderOf(heap->largeCells.data[i])->marked)
            verify.large.findOrInsert(uintptr_t(heap->largeCells.data[i]), 0);
    }
    PrJsHeapStats stats = heap->stats;
    RawArray<JsWeak*> weakLive = heap->weakLive;
    heap->weakLive = {};
    RawArray<JsShape*> transitionParents = heap->transitionParents;
    heap->transitionParents = {};
    // The marks under check keep the realms that they reached, as they keep their cells, which may be more than a full
    // mark reaches, as an incremental marking's are.
    uint32_t realmEpoch = heap->realmEpoch;
    RawArray<uint32_t> realmEpochs{};
    for (uint32_t i = 0; i < heap->realms.count; ++i)
        realmEpochs.push(heap->realms.data[i]->markEpoch);
    clearMarks(heap);
    heap->liveRoots.clear();
    heap->verify = &verify;
    markFull(heap);
    heap->verify = nullptr;
    heap->tracing = nullptr;
    heap->realmEpoch = realmEpoch;
    for (uint32_t i = 0; i < heap->realms.count; ++i)
        heap->realms.data[i]->markEpoch = realmEpochs.data[i];
    realmEpochs.reset();
    heap->weakLive.reset();
    heap->weakLive = weakLive;
    heap->transitionParents.reset();
    heap->transitionParents = transitionParents;
    heap->stats = stats;
    for (uint32_t p = 0; p < heap->pages.count; ++p) {
        JsPage* page = heap->pages.data[p];
        uint32_t first = verify.pages.values.data[verify.pages.find(uintptr_t(page))];
        prMemCopy(page->marks, verify.words.data + first, sizeof(page->marks));
    }
    for (uint32_t i = 0; i < heap->largeCells.count; ++i) {
        JsCell* cell = heap->largeCells.data[i];
        jsLargeHeaderOf(cell)->marked = verify.large.find(uintptr_t(cell)) != kArrayMissing;
    }
    verify.words.reset();
    verify.pages.reset();
    verify.large.reset();
}
#endif

// Records a pause of the collector, a collection or a step of one, which began at `started`.
void recordPause(JsHeap* heap, PrClockTime started) {
    double elapsed = prClockElapsed(heap->clock, started);
    uint64_t took = elapsed > 0 ? uint64_t(elapsed * 1e6) : 0;
    heap->stats.collectionNanoseconds += took;
    heap->stats.lastCollectionNanoseconds = took;
    if (took > heap->stats.longestCollectionNanoseconds)
        heap->stats.longestCollectionNanoseconds = took;
}

// The allocations between minor collections: an interval, or a share of the roots that the last collection read, so
// that a collection reads at most kRootsPerAllocation roots for each cell allocated since the one before.
constexpr uint32_t kRootsPerAllocation = 4;

uint32_t minorInterval(const JsHeap* heap) {
    uint32_t share = heap->rootsScanned / kRootsPerAllocation;
    return share > kCollectionInterval ? share : kCollectionInterval;
}

// Sets the allocations after which the next collection runs: the minor interval, and half the heap besides where the
// next collection is full, so that the full collections of a heap that keeps what it makes wait as long as they would
// without generations.
void schedule(JsHeap* heap) {
    uint32_t interval = heap->fullDue ? minorInterval(heap) + heap->cellCount / 2 : minorInterval(heap);
    heap->collectionThreshold = heap->collectAlways ? 0 : interval;
}

// Ends a collection's sweep, and decides on the collections after it: after a full one, by the cells that it left, and
// after a minor one, by whether it freed most of the cells allocated before it.
void finishSweep(JsHeap* heap) {
    heap->sweeping = false;
    if (heap->sweepingMinor) {
        if (heap->sweepAllocated > heap->sweptCells * 2) {
            heap->minorBackoff = heap->minorBackoff == 0 ? 1 : heap->minorBackoff * 2;
            if (heap->minorBackoff > kMaxMinorBackoff)
                heap->minorBackoff = kMaxMinorBackoff;
            heap->fullsBeforeMinor = heap->minorBackoff - 1;
            heap->fullDue = true;
        } else {
            heap->minorBackoff = 0;
        }
    } else {
        heap->externalAtFull = heap->externalBytes;
        heap->fullThreshold = heap->cellCount * 2 > kFullInterval ? heap->cellCount * 2 : kFullInterval;
        heap->fullDue = heap->fullsBeforeMinor != 0;
        if (heap->fullDue)
            --heap->fullsBeforeMinor;
    }
    schedule(heap);
}

// A step of a collection's sweep, which once no page is left ends it.
void sweepStep(JsHeap* heap, PrClockTime started) {
    sweepPages(heap, kSweepStepPages);
    if (heap->unsweptCount == 0)
        finishSweep(heap);
    else
        heap->collectionThreshold = heap->allocatedSinceCollection + (heap->collectAlways ? 0 : kSweepStepInterval);
    recordPause(heap, started);
}

// Frees the realms that the host released and that a full collection did not reach. The collection retired their
// wrappers, whose finalizers read them, and the sweep that is yet to reach their other cells does not.
void freeUnreachedRealms(JsHeap* heap) {
    heap->realmsReleased = 0;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < heap->realms.count; ++i) {
        JsRealm* realm = heap->realms.data[i];
        if (realm->holds != 0 || realm->markEpoch == heap->realmEpoch)
            heap->realms.data[kept++] = realm;
        else
            jsRealmDestroy(realm);
    }
    heap->realms.count = kept;
}

// A collection, in a pause that began at `started`: a full one, at once or as the final step of an incremental marking,
// or a minor one, which marks from the roots and the remembered cells, and frees only young cells.
void collect(JsHeap* heap, CollectionKind kind, PrClockTime started) {
    bool full = kind != CollectionKind_Minor;
    heap->bytesAtCollection = prMemoryThreadAllocated();
    if (full)
        heap->bytesAtFull = heap->bytesAtCollection;
    giveBackAll(heap);
    heap->sweptCells = 0;
    heap->sweepAllocated = heap->allocatedSinceCollection;
    if (kind != CollectionKind_Incremental)
        heap->stats.marked = 0;
    heap->stats.freed = 0;
    ++heap->stats.collections;
    ++heap->cacheEpoch;
    if (kind == CollectionKind_Full)
        prMemZero(heap->numberStrings, sizeof(heap->numberStrings));
    heap->allocatedSinceCollection = 0;
    heap->liveRoots.clear();
    uint32_t firstWrapper = 0;
    if (kind == CollectionKind_Full) {
        ++heap->stats.fullCollections;
        clearMarks(heap);
        markFull(heap);
    } else if (kind == CollectionKind_Incremental) {
        ++heap->stats.fullCollections;
        remark(heap);
#if PR_ASSERTIONS
        if (heap->verifyMarks)
            verifyMarks(heap, "an incremental marking");
#endif
    } else {
        // Script writes a realm's fields, and a host its data, without a barrier, so each realm's are roots of a minor
        // collection: every realm lives until a full collection finds it unreached.
        ++heap->realmEpoch;
        firstWrapper = heap->wrappersOld;
        markRoots(heap, heap->scopeMarked);
        for (uint32_t i = 0; i < heap->realms.count; ++i)
            jsMarkRealm(heap, heap->realms.data[i]);
        for (uint32_t i = 0; i < heap->rememberedValues.count; ++i)
            jsMarkCell(heap, heap->rememberedValues.data[i]);
        // A remembered cell is marked already: its children are what the collection needs.
        for (uint32_t i = 0; i < heap->remembered.count; ++i)
            heap->markStack.push(heap->remembered.data[i]);
        drain(heap);
        // Marking only takes candidates away, so a collection that starts without one has none to judge.
        bool stateful = hasStatefulCandidate(heap, firstWrapper);
        if (stateful)
            reviveOldRoots(heap);
        for (;;) {
            bool marked = stateful && markStatefulWrappers(heap, firstWrapper);
            marked = markEphemerons(heap) || marked;
            if (!marked)
                break;
        }
#if PR_ASSERTIONS
        if (heap->verifyMarks)
            verifyMarks(heap, "a minor collection");
#endif
    }
    clearWeak(heap);
    clearTransitions(heap);

    // The wrappers that live keep their order, and those that the heap's table finds take their new places in it.
    uint32_t keptWrappers = firstWrapper;
    for (uint32_t i = firstWrapper; i < heap->wrapperCells.count; ++i) {
        JsWrapperObject* wrapper = heap->wrapperCells.data[i];
        if (jsCellIsMarked(wrapper))
            heap->wrapperCells.data[keptWrappers++] = wrapper;
        else
            retire(heap, wrapper);
    }
    heap->wrapperCells.count = keptWrappers;
    forgetRemembered(heap);
    deferSweep(heap, full);
    settle(heap);
    for (uint32_t i = firstWrapper; i < keptWrappers; ++i) {
        JsWrapperObject* wrapper = heap->wrapperCells.data[i];
        if (wrapper->hostClass->wrapperSlotFn == nullptr)
            *heap->wrappers.findOrInsert(uintptr_t(wrapper->handle), 0) = i;
    }
    heap->wrappersOld = keptWrappers;
    heap->scopeMarked = heap->scope.count;
    if (full)
        freeUnreachedRealms(heap);
    if (kind == CollectionKind_Full) {
        sweepPages(heap, heap->unsweptCount);
        finishSweep(heap);
    } else if (full) {
        heap->collectionThreshold = heap->allocatedSinceCollection + (heap->collectAlways ? 0 : kSweepStepInterval);
    } else {
        heap->collectionThreshold = heap->collectAlways ? 0 : minorInterval(heap);
    }
    recordPause(heap, started);
}

// Starts a full collection that marks in steps (markStep): the marks clear, and the roots are marked.
void startMarking(JsHeap* heap, PrClockTime started) {
    heap->stats.marked = 0;
    heap->liveRoots.clear();
    prMemZero(heap->numberStrings, sizeof(heap->numberStrings));
    clearMarks(heap);
    heap->marking = true;
    markRoots(heap, 0);
    heap->allocatedSinceCollection = 0;
    heap->collectionThreshold = heap->collectAlways ? 0 : kMarkStepInterval;
    recordPause(heap, started);
}

// A step of a full collection's marking, which traces in proportion to what was allocated since the step before, and
// finishes the collection once nothing is left to trace.
void markStep(JsHeap* heap, PrClockTime started) {
    uint32_t budget = heap->allocatedSinceCollection * kMarkStepRatio + kMarkStepMinimum;
    retrace(heap);
    if (drainSome(heap, budget)) {
        heap->marking = false;
        collect(heap, CollectionKind_Incremental, started);
        return;
    }
    heap->allocatedSinceCollection = 0;
    heap->collectionThreshold = heap->collectAlways ? 0 : kMarkStepInterval;
    recordPause(heap, started);
}

// The concatenation of `a` and `b`, a rope once they are long enough, whatever its length (jsStringConcat checks it).
JsString* joinStrings(JsHeap* heap, const JsString* a, const JsString* b);

// The deepest edge of ropes that withoutEdgeUnit makes anew.
constexpr uint32_t kMaxEdgeRopes = 32;

// `string` without its last code unit, or with `last` false its first, a lone surrogate's three bytes: the leaf at that
// edge is copied without them, and the ropes along the edge are made anew around it, sharing the rest. Returns null for
// an edge deeper than kMaxEdgeRopes.
JsString* PR_NULLABLE withoutEdgeUnit(JsHeap* heap, const JsString* string, bool last) {
    const JsString* edge[kMaxEdgeRopes];
    uint32_t depth = 0;
    const JsString* leaf = string;
    while (leaf->form == JsStringForm_Rope) {
        if (depth == kMaxEdgeRopes)
            return nullptr;
        edge[depth++] = leaf;
        leaf = last ? jsStringRope(leaf)->right : jsStringRope(leaf)->left;
    }
    PrStringView text = jsStringView(leaf);
    PrStringView kept = last ? PrStringView{text.data, text.size - 3} : PrStringView{text.data + 3, text.size - 3};
    JsString* made = stringOfText(heap, kept, leaf->length - 1);
    while (depth-- != 0) {
        const JsRope* rope = jsStringRope(edge[depth]);
        made = last ? joinStrings(heap, rope->left, made) : joinStrings(heap, made, rope->right);
    }
    return made;
}

JsString* joinStrings(JsHeap* heap, const JsString* a, const JsString* b) {
    if (a->length == 0)
        return const_cast<JsString*>(b);
    if (b->length == 0)
        return const_cast<JsString*>(a);
    PrStringView last = jsStringView(lastLeaf(a));
    PrStringView first = jsStringView(firstLeaf(b));
    bool joins = endsWithHighSurrogate(last) && lowSurrogateAt(first, 0);
    if (!joins && uint64_t(a->size) + b->size >= kRopeSize) {
        JsCell* cell = jsAllocate(heap, JsCellKind_String, sizeof(JsString) + sizeof(JsRope));
        JsString* string = static_cast<JsString*>(cell);
        string->form = JsStringForm_Rope;
        string->size = a->size + b->size;
        string->length = a->length + b->length;
        string->atom = kJsNone;
        *reinterpret_cast<JsRope*>(string + 1) = {a, b};
        return string;
    }
    if (joins) {
        // The halves become one pair between the rest of each string, which stays as it is, so that a string built a
        // unit at a time is not copied at each pair.
        uint32_t high = (uint32_t(uint8_t(last.data[last.size - 2])) & 0x0f) << 6 |
            (uint32_t(uint8_t(last.data[last.size - 1])) & 0x3f);
        uint32_t low = (uint32_t(uint8_t(first.data[1])) & 0x0f) << 6 | (uint32_t(uint8_t(first.data[2])) & 0x3f);
        JsString* head = withoutEdgeUnit(heap, a, true);
        JsString* tail = head != nullptr ? withoutEdgeUnit(heap, b, false) : nullptr;
        if (tail != nullptr) {
            char bytes[kPrUtf8MaxBytes];
            uint32_t size = prWtf8Encode(0x10000 + (high << 10 | low), bytes);
            JsString* pair = stringOfText(heap, {bytes, size}, 2);
            return joinStrings(heap, joinStrings(heap, head, pair), tail);
        }
        JsStringBuilder builder = {};
        builder.append(a);
        builder.append(b);
        return builder.finishBounded(heap);
    }
    JsString* string = newString(heap, a->size + b->size);
    prMemCopy(stringBytes(string), jsStringBytes(a), a->size);
    prMemCopy(stringBytes(string) + a->size, jsStringBytes(b), b->size);
    return finishString(string, a->length + b->length);
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// Values

void jsRemember(JsCell* cell) {
    JsHeap* heap = jsCellHeap(cell);
    cell->remembered = true;
    heap->remembered.push(cell);
}

void jsStringFlatten(const JsString* string) {
    PR_ASSERT(string->form == JsStringForm_Rope);
    char* text = static_cast<char*>(prMemoryAlloc(string->size));
    // The strings to copy, the next last. A rope that appending made leans left as deep as its appends, so the walk
    // keeps a stack of its own.
    RawArray<const JsString*> pending{};
    pending.push(string);
    uint32_t at = 0;
    while (pending.count != 0) {
        const JsString* part = pending.last();
        pending.pop();
        if (part->form == JsStringForm_Rope) {
            const JsRope* rope = jsStringRope(part);
            pending.push(rope->right);
            pending.push(rope->left);
            continue;
        }
        PrStringView view = jsStringView(part);
        prMemCopy(text + at, view.data, view.size);
        at += uint32_t(view.size);
    }
    pending.reset();
    PR_ASSERT(at == string->size);
    JsString* flat = const_cast<JsString*>(string);
    *reinterpret_cast<char**>(flat + 1) = text;
    flat->form = JsStringForm_Flattened;
    flat->hash = textHash({text, string->size});
}

// ---------------------------------------------------------------------------------------------------------------------
// Tables

void JsHashTable::reset() {
    keys.reset();
    values.reset();
    count = 0;
}

void JsHashTable::clear() {
    if (keys.count != 0)
        prMemZero(keys.data, size_t(keys.count) * sizeof(uint64_t));
    count = 0;
}

uint32_t JsHashTable::find(uint64_t key) const {
    if (keys.count == 0)
        return kArrayMissing;
    uint32_t at = tableSlot(*this, key);
    return keys.data[at] == key ? at : kArrayMissing;
}

uint32_t* JsHashTable::findOrInsert(uint64_t key, uint32_t initial) {
    if ((count + 1) * 2 > keys.count)
        tableGrow(this);
    uint32_t at = tableSlot(*this, key);
    if (keys.data[at] != key) {
        keys.data[at] = key;
        values.data[at] = initial;
        ++count;
    }
    return &values.data[at];
}

void JsHashTable::remove(uint64_t key) {
    uint32_t at = find(key);
    if (at == kArrayMissing)
        return;
    // Shifting the entries after the hole back keeps every probe sequence unbroken.
    uint32_t mask = keys.count - 1;
    uint32_t hole = at;
    for (uint32_t next = (hole + 1) & mask; keys.data[next] != 0; next = (next + 1) & mask) {
        uint32_t home = tableHash(keys.data[next]) & mask;
        if (((next - home) & mask) >= ((next - hole) & mask)) {
            keys.data[hole] = keys.data[next];
            values.data[hole] = values.data[next];
            hole = next;
        }
    }
    keys.data[hole] = 0;
    --count;
}

// ---------------------------------------------------------------------------------------------------------------------
// Cells and collection

void jsRealmDestroy(JsRealm* realm) {
    for (uint32_t i = realm->data.count; i-- != 0;)
        realm->data.data[i].destroy(realm->data.data[i].data);
    realm->data.reset();
    if (realm->holds == 0 && realm->freedFn != nullptr)
        realm->freedFn(realm->hostContext);
    realm->hostPrototypes.reset();
    realm->hostPrototypeObjects.reset();
    realm->hostUnforgeables.reset();
    realm->hostUnforgeableShapes.reset();
    for (uint32_t i = 0; i < realm->classes.count; ++i) {
        prRawStringReset(&realm->classes.data[i].qualifiedName);
        for (uint32_t k = 0; k < realm->classes.data[i].extensions.count; ++k)
            jsClassExtensionReset(&realm->classes.data[i].extensions.data[k]);
        realm->classes.data[i].extensions.reset();
        for (JsClassFactory& factory : realm->classes.data[i].factories)
            prRawStringReset(&factory.name);
        realm->classes.data[i].factories.reset();
    }
    realm->classes.reset();
    realm->classNames.reset();
    realm->classOfHost.reset();
    realm->importsFree.reset();
    prMemoryFree(realm);
}

bool JsValueStack::grow(uint64_t size) {
    if (size > kJsStackSize - count)
        return false;
    uint64_t needed = alignUp(uint64_t(count) + size, uint64_t(kStackChunk));
    uint32_t end = uint32_t(needed < kJsStackSize ? needed : kJsStackSize);
    prVmemCommit(data + committed, (end - committed) * sizeof(PrJsValue));
    committed = end;
    return true;
}

void jsValueStackInit(JsValueStack* stack) {
    *stack = {.data = static_cast<PrJsValue*>(prVmemReserve(size_t(kJsStackSize) * sizeof(PrJsValue)))};
}

void jsValueStackDestroy(JsValueStack* stack) {
    prVmemFree(stack->data, size_t(kJsStackSize) * sizeof(PrJsValue));
    *stack = {};
}

void jsValueStackTrim(JsValueStack* stack) {
    uint32_t keep = (stack->count / kStackChunk + 2) * kStackChunk;
    if (keep >= stack->committed)
        return;
    prVmemDecommit(stack->data + keep, (stack->committed - keep) * sizeof(PrJsValue));
    stack->committed = keep;
}

bool jsStackExhausted(JsHeap* heap) {
    char marker = 0;
    uintptr_t here = uintptr_t(&marker);
    if (heap->depth == 0) {
        heap->stackBase = here;
        return false;
    }
    return heap->stackBase - here > heap->nativeStackSize;
}

void jsStackMark(JsHeap* heap) {
    char marker = 0;
    if (heap->depth == 0)
        heap->stackBase = uintptr_t(&marker);
}

bool jsStackPassed(const JsHeap* heap) {
    char marker = 0;
    return heap->stackBase - uintptr_t(&marker) > heap->nativeStackSize;
}

void jsHeapInit(JsHeap* heap) {
    heap->cacheEpoch = 1;
    heap->nativeStackSize = kJsNativeStackSize;
    heap->maxStringLength = kJsMaxStringLength;
    heap->maxRegexBacktrackBytes = kPrRegexMaxBacktrackBytes;
    heap->localZone = PrTimeZone_UTC;
    heap->collectionThreshold = kCollectionInterval;
    heap->bytesAtCollection = prMemoryThreadAllocated();
    heap->bytesAtFull = heap->bytesAtCollection;
    heap->bytesCountdown = kJsBytesCheckInterval;
    heap->fullThreshold = kFullInterval;
    heap->verifyMarks = PR_ASSERTIONS != 0;
    jsValueStackInit(&heap->stack);
    heap->nameLength = jsNameFromText(heap, "length");
    heap->namePrototype = jsNameFromText(heap, "prototype");
    heap->nameConstructor = jsNameFromText(heap, "constructor");
    heap->nameName = jsNameFromText(heap, "name");
    heap->nameMessage = jsNameFromText(heap, "message");
    heap->nameValueOf = jsNameFromText(heap, "valueOf");
    heap->nameDone = jsNameFromText(heap, "done");
    heap->nameValue = jsNameFromText(heap, "value");
    heap->nameNext = jsNameFromText(heap, "next");
    heap->nameToString = jsNameFromText(heap, "toString");
    heap->nameCallee = jsNameFromText(heap, "callee");
    heap->nameCaller = jsNameFromText(heap, "caller");
    heap->nameArguments = jsNameFromText(heap, "arguments");
    jsSymbolHeapInit(heap);
    jsWeakRefHeapInit(heap);
    jsRegExpHeapInit(heap);
    heap->scope.clear();
}

JsCell* jsAllocate(JsHeap* heap, JsCellKind kind, size_t size) {
    JsCell* cell;
    if (size > kJsLargestSmallCell) {
        JsLargeHeader* header = static_cast<JsLargeHeader*>(prMemoryAllocZeroed(sizeof(JsLargeHeader) + size));
        header->heap = heap;
        header->size = size;
        jsHeapAdjustExternal(heap, int64_t(size));
        cell = reinterpret_cast<JsCell*>(header + 1);
        cell->large = true;
        heap->largeCells.push(cell);
    } else {
        uint32_t sizeClass = kSizeClassOf.classes[(size + kJsGranule - 1) / kJsGranule];
        JsAllocator& allocator = heap->allocators[sizeClass];
        if (allocator.free != nullptr) {
            cell = allocator.free;
            PR_ASSERT(jsPageOf(cell) == allocator.page);
            PR_ASSERT(cell->kind == JsCellKind_Free);
            allocator.free = allocator.free->nextFree;
        } else if (allocator.bump != allocator.end) {
            cell = reinterpret_cast<JsCell*>(allocator.bump);
            allocator.bump += kSizeClasses[sizeClass];
        } else {
            cell = allocateSlow(heap, sizeClass);
        }
        prMemUnpoison(cell, kSizeClasses[sizeClass]);
        zeroCell(cell, size);
    }
    cell->kind = kind;
    ++heap->cellCount;
    if (kind == JsCellKind_Object)
        ++heap->objectCount;
    ++heap->allocatedSinceCollection;
    heap->scope.push(cell);
    return cell;
}

size_t jsCellSize(size_t size) {
    if (size > kJsLargestSmallCell)
        return size;
    return kSizeClasses[kSizeClassOf.classes[(size + kJsGranule - 1) / kJsGranule]];
}

void jsCollect(JsHeap* heap) {
    // Bytes allocated since the last full collection, many times what makes a collection due, make the next one full,
    // for the memory that cells which died old hold.
    size_t bytes = prMemoryThreadAllocated();
    if (bytes - heap->bytesAtFull >= kFullCollectionBytes)
        heap->externalDue = true;
    if (heap->externalDue) {
        heap->externalDue = false;
        jsCollectFull(heap);
        return;
    }
    // The bytes due a collection make it due now, as an allocation of cells would.
    bool bytesDue = bytes - heap->bytesAtCollection >= kJsCollectionBytes;
    if (bytesDue && heap->collectionThreshold > heap->allocatedSinceCollection)
        heap->collectionThreshold = heap->allocatedSinceCollection;
    PrClockTime started = prClockNow(heap->clock);
    if (heap->sweeping && !heap->sweepingMinor) {
        sweepStep(heap, started);
        return;
    }
    // A minor collection's sweep ends as the next collection is due, which may then wait longer, as the end decides,
    // unless the bytes made it due.
    if (heap->sweeping) {
        sweepPages(heap, heap->unsweptCount);
        finishSweep(heap);
        if (!bytesDue && heap->allocatedSinceCollection < heap->collectionThreshold) {
            recordPause(heap, started);
            return;
        }
    }
    if (heap->marking)
        markStep(heap, started);
    else if (heap->fullDue || heap->cellCount >= heap->fullThreshold || heap->realmsReleased >= kRealmsBeforeFull)
        startMarking(heap, started);
    else
        collect(heap, CollectionKind_Minor, started);
}

// A sweep that is under way finishes first. A marking that is under way is dropped, and its traced cells stay old, as a
// full collection's survivors are.
void jsCollectFull(JsHeap* heap) {
    if (heap->sweeping) {
        sweepPages(heap, heap->unsweptCount);
        finishSweep(heap);
    }
    if (heap->marking) {
        heap->marking = false;
        heap->markStack.clear();
        heap->weakLive.clear();
        heap->transitionParents.clear();
    }
    collect(heap, CollectionKind_Full, prClockNow(heap->clock));
}

void jsReviveRootOf(JsHeap* heap, const PrJsHostClass* hostClass, void* handle) {
    reviveRoot(heap, rootOfHandle(hostClass, handle));
}

JsShape* PR_NULLABLE jsHostUnforgeableShape(const JsRealm* realm, const PrJsHostClass* hostClass) {
    uint32_t found = realm->hostPrototypes.find(uintptr_t(hostClass));
    if (found == kArrayMissing)
        return nullptr;
    return realm->hostUnforgeableShapes.data[realm->hostPrototypes.values.data[found]];
}

JsObject* PR_NULLABLE jsHostPrototype(const JsRealm* realm, const PrJsHostClass* hostClass) {
    uint32_t found = realm->hostPrototypes.find(uintptr_t(hostClass));
    if (found == kArrayMissing)
        return nullptr;
    return realm->hostPrototypeObjects.data[realm->hostPrototypes.values.data[found]];
}

void jsEnqueueJob(JsHeap* heap, const JsJob& job) {
    // What lets go of the heap's jobs or data as it goes may queue a job, which would never run.
    if (heap->destroying) {
        if (job.hostDrop != nullptr)
            job.hostDrop(job.data);
        return;
    }
    JsJob* queued = alloc<JsJob>();
    *queued = job;
    queued->heap = heap;
    queued->previous = heap->jobsLast;
    queued->next = nullptr;
    *(heap->jobsLast != nullptr ? &heap->jobsLast->next : &heap->jobsFirst) = queued;
    heap->jobsLast = queued;
    if (heap->enqueueJobFn != nullptr)
        heap->enqueueJobFn(heap->enqueueJobContext, static_cast<PrJsJob*>(queued));
}

void jsUnlinkJob(JsJob* job) {
    JsHeap* heap = job->heap;
    *(job->previous != nullptr ? &job->previous->next : &heap->jobsFirst) = job->next;
    *(job->next != nullptr ? &job->next->previous : &heap->jobsLast) = job->previous;
    job->previous = nullptr;
    job->next = nullptr;
}

void jsKeepDuringJob(JsHeap* heap, JsCell* cell) {
    if (cell->kept)
        return;
    cell->kept = true;
    heap->kept.push(cell);
}

void jsClearKeptObjects(JsHeap* heap) {
    for (JsCell* cell : heap->kept)
        cell->kept = false;
    heap->kept.clear();
}

void jsMarkValue(JsHeap* heap, PrJsValue value) {
    jsMarkCell(heap, jsCellOf(value));
}

void jsMarkCell(JsHeap* heap, JsCell* PR_NULLABLE cell) {
    if (cell == nullptr)
        return;
    if (cell->large) {
        JsLargeHeader* header = jsLargeHeaderOf(cell);
        if (header->marked)
            return;
        header->marked = true;
    } else {
        size_t bit = jsMarkBit(cell);
        uint64_t& word = jsPageOf(cell)->marks[bit / 64];
        uint64_t mask = uint64_t(1) << (bit % 64);
        if ((word & mask) != 0)
            return;
        word |= mask;
    }
#if PR_ASSERTIONS
    if (heap->verify != nullptr && !verifyMarked(heap->verify, cell))
        reportMissed(heap, cell);
#endif
    heap->markStack.push(cell);
}

void jsMarkRealm(JsHeap* heap, JsRealm* PR_NULLABLE realm) {
    if (realm == nullptr || realm->markEpoch == heap->realmEpoch)
        return;
    realm->markEpoch = heap->realmEpoch;
    markRealmFields(heap, realm);
}

void jsHeapAdjustExternal(JsHeap* heap, int64_t bytes) {
    PR_ASSERT(bytes >= 0 || uint64_t(-bytes) <= heap->externalBytes);
    heap->externalBytes += uint64_t(bytes);
    uint64_t allowance = heap->externalAtFull > kExternalInterval ? heap->externalAtFull : kExternalInterval;
    if (bytes > 0 && heap->externalBytes > heap->externalAtFull + allowance) {
        heap->externalDue = true;
        heap->collectionThreshold = heap->allocatedSinceCollection;
    }
}

void jsHeapReset(JsHeap* heap) {
    giveBackAll(heap);
    for (RawArray<JsPage*>& unswept : heap->unswept)
        unswept.reset();
    for (RawArray<JsPage*>& available : heap->available)
        available.reset();
    heap->unsweptCount = 0;
    heap->sweeping = false;
    for (uint32_t p = 0; p < heap->pages.count; ++p) {
        JsPage* page = heap->pages.data[p];
        for (uint32_t i = 0; i < page->count; ++i) {
            JsCell* cell = pageCell(page, i);
            if (cell->kind != JsCellKind_Free)
                finalizeCell(heap, cell, false);
        }
        prMemUnpoison(page, kJsPageSize);
    }
    heap->pages.reset();
    heap->emptyPages.reset();
    heap->reservedPages.reset();
    for (uint32_t i = 0; i < heap->chunks.count; ++i)
        prVmemFree(heap->chunks.data[i], kChunkReservation);
    heap->chunks.reset();
    for (uint32_t i = 0; i < heap->largeCells.count; ++i) {
        finalizeCell(heap, heap->largeCells.data[i], false);
        freeLarge(heap->largeCells.data[i]);
    }
    heap->largeCells.reset();
    prMemZero(heap->numberStrings, sizeof(heap->numberStrings));
    heap->names.reset();
    heap->nameChains.reset();
    heap->symbols.reset();
    heap->freeSymbols.reset();
    heap->nameTable.reset();
    heap->wrappers.reset();
    heap->wrapperCells.reset();
    heap->scope.reset();
    heap->roots.reset();
    heap->joining.reset();
    jsValueStackDestroy(&heap->stack);
    prMemoryFree(heap->activations);
    heap->realms.reset();
    heap->markStack.reset();
    heap->marking = false;
    heap->liveRoots.reset();
    heap->weakLive.reset();
    heap->ephemeronWaiting.reset();
    heap->ephemeronValues.reset();
    heap->transitionParents.reset();
    heap->kept.reset();
    heap->asyncWaiters.reset();
}

// ---------------------------------------------------------------------------------------------------------------------
// Strings and names

JsString* jsStringFromText(JsHeap* heap, PrStringView text) {
    uint32_t length = 0;
    if (textLength(text, &length))
        return stringOfText(heap, text, length);
    PrTextBuffer formed = {};
    prTextBufferAppendWtf8(&formed, text);
    PrStringView view = {formed.data, formed.size};
    bool ok = textLength(view, &length);
    PR_ASSERT(ok);
    (void)ok;
    JsString* string = stringOfText(heap, view, length);
    prTextBufferReset(&formed);
    return string;
}

JsString* jsStringFromUnits(JsHeap* heap, const uint16_t* PR_NULLABLE units, uint32_t count) {
    uint32_t size = prWtf8FromUtf16(units, count, nullptr, 0);
    PR_ASSERT(size != kPrWtf8Invalid);
    JsString* string = newString(heap, size);
    prWtf8FromUtf16(units, count, stringBytes(string), size);
    return finishString(string, count);
}

JsString* PR_NULLABLE jsStringFromTextWithin(JsRealm* realm, PrStringView text) {
    // A unit takes at least one byte, and the longest string's text fits in 32 bits (kJsMaxStringLength).
    uint32_t length = 0;
    bool fits = text.size <= size_t(kJsMaxStringLength) * 3;
    if (fits && textLength(text, &length))
        fits = length <= kJsMaxStringLength;
    if (!fits) {
        jsThrow(realm, PrJsErrorKind_RangeError, "the string is too long");
        return nullptr;
    }
    JsString* string = jsStringFromText(realm->heap, text);
    if (string->length > realm->heap->maxStringLength) {
        jsThrow(realm, PrJsErrorKind_RangeError, "the string is too long");
        return nullptr;
    }
    return string;
}

bool jsStringEquals(const JsString* a, const JsString* b) {
    if (a == b)
        return true;
    if (a->size != b->size)
        return false;
    // Reading the texts makes ropes flat, which their hashes wait on.
    const char* x = jsStringBytes(a);
    const char* y = jsStringBytes(b);
    return a->hash == b->hash && prMemEquals(x, y, a->size);
}

int jsStringCompare(const JsString* a, const JsString* b) {
    uint32_t common = a->size < b->size ? a->size : b->size;
    const char* x = jsStringBytes(a);
    const char* y = jsStringBytes(b);
    uint32_t at = 0;
    while (at < common && x[at] == y[at])
        ++at;
    if (at == common)
        return a->size < b->size ? -1 : a->size > b->size ? 1 : 0;
    // Bytes order code points. Units order them the same way except where a code point above U+FFFF, whose first unit
    // is a high surrogate, meets one from U+E000, so the code points where the strings first differ settle it.
    while (at > 0 && (uint8_t(x[at]) & 0xc0) == 0x80)
        --at;
    uint32_t p = 0;
    uint32_t q = 0;
    prWtf8Decode(jsStringView(a), at, &p);
    prWtf8Decode(jsStringView(b), at, &q);
    auto units = [](uint32_t codePoint) -> uint32_t {
        if (codePoint < 0x10000)
            return codePoint << 16;
        return (0xd800 + ((codePoint - 0x10000) >> 10)) << 16 | (0xdc00 + ((codePoint - 0x10000) & 0x3ff));
    };
    return units(p) < units(q) ? -1 : 1;
}

JsString* PR_NULLABLE jsStringConcat(JsRealm* realm, const JsString* a, const JsString* b) {
    if (a->length != 0 && b->length != 0 && uint64_t(a->length) + b->length > realm->heap->maxStringLength) {
        jsThrow(realm, PrJsErrorKind_RangeError, "the string is too long");
        return nullptr;
    }
    return joinStrings(realm->heap, a, b);
}

JsString* jsStringAffix(JsHeap* heap, PrStringView before, const JsString* string, PrStringView after) {
    PR_ASSERT(before.size + after.size <= 16);
    JsString* joined = const_cast<JsString*>(string);
    if (before.size != 0)
        joined = joinStrings(heap, stringOfText(heap, before, uint32_t(before.size)), joined);
    if (after.size != 0)
        joined = joinStrings(heap, joined, stringOfText(heap, after, uint32_t(after.size)));
    return joined;
}

JsString* jsStringSlice(JsHeap* heap, const JsString* string, uint32_t start, uint32_t end) {
    if (start == 0 && end == string->length)
        return const_cast<JsString*>(string);
    if (start >= end)
        return stringOfText(heap, {}, 0);
    if (jsStringIsAscii(string))
        return stringOfText(heap, {jsStringBytes(string) + start, size_t(end - start)}, end - start);
    JsStringBuilder builder = {};
    builder.appendSlice(string, start, end);
    return builder.finishBounded(heap);
}

uint32_t jsTextUnit(PrStringView text, uint32_t offset, uint16_t* out) {
    uint8_t byte = uint8_t(text.data[offset]);
    if (byte < 0x80) {
        *out = byte;
        return 1;
    }
    uint32_t codePoint = 0;
    if ((byte & 0xc0) == 0x80) {
        prWtf8Decode(text, offset - 2, &codePoint);
        *out = uint16_t(0xdc00 + ((codePoint - 0x10000) & 0x3ff));
        return 2;
    }
    uint32_t size = prWtf8Decode(text, offset, &codePoint);
    if (codePoint < 0x10000) {
        *out = uint16_t(codePoint);
        return size;
    }
    *out = uint16_t(0xd800 + ((codePoint - 0x10000) >> 10));
    return 2;
}

uint32_t jsStringOffset(const JsString* string, uint32_t unit) {
    PR_ASSERT(unit <= string->length);
    if (jsStringIsAscii(string))
        return unit;
    if (unit == string->length)
        return string->size;
    uint32_t offset = 0;
    uint32_t at = 0;
    if (string->length > kJsStringStride) {
        if (string->index == nullptr)
            buildIndex(string);
        at = unit / kJsStringStride * kJsStringStride;
        offset = string->index[unit / kJsStringStride];
    }
    PrStringView text = jsStringView(string);
    uint16_t ignored = 0;
    for (; at < unit; ++at)
        offset += jsTextUnit(text, offset, &ignored);
    return offset;
}

uint32_t jsStringUnitIndex(const JsString* string, uint32_t offset) {
    PR_ASSERT(offset <= string->size);
    if (jsStringIsAscii(string))
        return offset;
    uint32_t at = 0;
    uint32_t unit = 0;
    if (string->length > kJsStringStride) {
        if (string->index == nullptr)
            buildIndex(string);
        uint32_t low = 0;
        uint32_t high = string->length / kJsStringStride;
        while (low < high) {
            uint32_t middle = (low + high + 1) / 2;
            if (string->index[middle] <= offset)
                low = middle;
            else
                high = middle - 1;
        }
        at = string->index[low];
        unit = low * kJsStringStride;
    }
    PrStringView text = jsStringView(string);
    uint16_t ignored = 0;
    while (at < offset) {
        at += jsTextUnit(text, at, &ignored);
        ++unit;
    }
    return unit;
}

uint16_t jsStringUnitAt(const JsString* string, uint32_t unit) {
    PR_ASSERT(unit < string->length);
    if (jsStringIsAscii(string))
        return uint8_t(jsStringBytes(string)[unit]);
    uint16_t out = 0;
    jsTextUnit(jsStringView(string), jsStringOffset(string, unit), &out);
    return out;
}

void jsStringReadUnits(const JsString* string, uint32_t start, uint32_t count, uint16_t* PR_NULLABLE out) {
    PR_ASSERT(start <= string->length && count <= string->length - start);
    if (jsStringIsAscii(string)) {
        const char* bytes = jsStringBytes(string) + start;
        for (uint32_t i = 0; i < count; ++i)
            out[i] = uint8_t(bytes[i]);
        return;
    }
    PrStringView text = jsStringView(string);
    uint32_t offset = jsStringOffset(string, start);
    for (uint32_t i = 0; i < count; ++i)
        offset += jsTextUnit(text, offset, &out[i]);
}

uint32_t jsStringCodePointAt(const JsString* string, uint32_t unit, uint32_t* PR_NULLABLE units) {
    PR_ASSERT(unit < string->length);
    uint32_t codePoint = 0;
    uint32_t count = 1;
    if (jsStringIsAscii(string)) {
        codePoint = uint8_t(jsStringBytes(string)[unit]);
    } else {
        PrStringView text = jsStringView(string);
        uint32_t offset = jsStringOffset(string, unit);
        if (betweenHalves(text, offset)) {
            uint16_t low = 0;
            jsTextUnit(text, offset, &low);
            codePoint = low;
        } else {
            prWtf8Decode(text, offset, &codePoint);
            count = codePoint >= 0x10000 ? 2 : 1;
        }
    }
    if (units != nullptr)
        *units = count;
    return codePoint;
}

bool jsStringMatchesAt(const JsString* haystack, const JsString* needle, uint32_t at) {
    if (at > haystack->length || needle->length > haystack->length - at)
        return false;
    if (matchesHalves(needle))
        return unitsMatchAt(haystack, needle, at);
    uint32_t offset = jsStringOffset(haystack, at);
    if (needle->size == 0)
        return true;
    if (betweenHalves(jsStringView(haystack), offset) || needle->size > haystack->size - offset)
        return false;
    return prMemEquals(jsStringBytes(haystack) + offset, jsStringBytes(needle), needle->size);
}

uint32_t jsStringFind(const JsString* haystack, const JsString* needle, uint32_t from) {
    if (from > haystack->length || needle->length > haystack->length - from)
        return kJsNone;
    if (matchesHalves(needle))
        return findUnits(haystack, needle, from, haystack->length, false);
    if (needle->size == 0)
        return from;
    PrStringView text = jsStringView(haystack);
    uint32_t offset = jsStringOffset(haystack, from);
    if (betweenHalves(text, offset))
        offset += 2;
    size_t found = prStringFindFrom(text, jsStringView(needle), offset);
    return found == text.size ? kJsNone : jsStringUnitIndex(haystack, uint32_t(found));
}

uint32_t jsStringFindLast(const JsString* haystack, const JsString* needle, uint32_t at) {
    if (needle->length > haystack->length)
        return kJsNone;
    uint32_t last = haystack->length - needle->length;
    if (at > last)
        at = last;
    if (matchesHalves(needle))
        return findUnits(haystack, needle, 0, at + needle->length, true);
    if (needle->size == 0)
        return at;
    PrStringView text = jsStringView(haystack);
    uint32_t offset = jsStringOffset(haystack, at);
    if (betweenHalves(text, offset))
        offset -= 2;
    size_t end = offset + needle->size < text.size ? offset + needle->size : text.size;
    size_t found = prStringFindLast({text.data, end}, jsStringView(needle));
    return found == end ? kJsNone : jsStringUnitIndex(haystack, uint32_t(found));
}

bool JsStringBuilder::fits(uint64_t units) {
    if (!tooLong && uint64_t(length) + units > (limit != 0 ? limit : kJsMaxStringLength))
        tooLong = true;
    return !tooLong;
}

void JsStringBuilder::append(const JsString* string) {
    appendText(jsStringView(string), string->length);
}

void JsStringBuilder::appendSlice(const JsString* string, uint32_t start, uint32_t end) {
    SliceParts parts = sliceParts(string, start, end);
    if (parts.lead != 0)
        appendUnit(parts.lead);
    appendText(parts.body, parts.bodyLength);
    if (parts.trail != 0)
        appendUnit(parts.trail);
}

void JsStringBuilder::appendText(PrStringView part, uint32_t partLength) {
    if (part.size == 0 || !fits(partLength))
        return;
    if (lowSurrogateAt(part, 0) && text.size >= 3 && highSurrogateAt({text.data, text.size}, text.size - 3)) {
        uint32_t low = 0;
        prWtf8Decode(part, 0, &low);
        prTextBufferAppendWtf8CodePoint(&text, low);
        part = {part.data + 3, part.size - 3};
    }
    prTextBufferAppend(&text, part);
    length += partLength;
}

void JsStringBuilder::appendText(PrStringView part) {
    uint64_t units = 0;
    for (size_t i = 0; i < part.size; ++i) {
        uint8_t byte = uint8_t(part.data[i]);
        units += ((byte & 0xc0) != 0x80 ? 1u : 0u) + (byte >= 0xf0 ? 1u : 0u);
    }
    if (fits(units))
        appendText(part, uint32_t(units));
}

void JsStringBuilder::appendAscii(PrStringView ascii) {
    if (!fits(ascii.size))
        return;
    prTextBufferAppend(&text, ascii);
    length += uint32_t(ascii.size);
}

void JsStringBuilder::appendUnit(uint16_t unit) {
    if (!fits(1))
        return;
    if (unit < 0x80) {
        char byte = char(unit);
        prTextBufferAppend(&text, {&byte, 1});
    } else {
        prTextBufferAppendWtf8CodePoint(&text, unit);
    }
    ++length;
}

void JsStringBuilder::appendCodePoint(uint32_t codePoint) {
    if (codePoint < 0x10000) {
        appendUnit(uint16_t(codePoint));
        return;
    }
    if (!fits(2))
        return;
    prTextBufferAppendWtf8CodePoint(&text, codePoint);
    length += 2;
}

bool JsStringBuilder::finish(JsRealm* realm, PrJsValue* out) {
    if (tooLong || length > realm->heap->maxStringLength) {
        reset();
        return jsThrow(realm, PrJsErrorKind_RangeError, "the string is too long");
    }
    *out = jsCellValue(finishBounded(realm->heap));
    return true;
}

JsString* JsStringBuilder::finishBounded(JsHeap* heap) {
    PR_ASSERT(!tooLong);
    JsString* string = stringOfText(heap, {text.data, text.size}, length);
    reset();
    return string;
}

void JsStringBuilder::reset() {
    prTextBufferReset(&text);
    length = 0;
    tooLong = false;
}

uint32_t jsName(JsHeap* heap, const JsString* string) {
    if (string->atom != kJsNone)
        return string->atom;
    // Reading the text makes a rope flat, which its hash waits on.
    PrStringView text = jsStringView(string);
    return nameOfText(heap, text, string->length, string->hash);
}

uint32_t jsNameFromText(JsHeap* heap, PrStringView text) {
    uint32_t length = 0;
    if (textLength(text, &length))
        return nameOfText(heap, text, length, textHash(text));
    PrTextBuffer formed = {};
    prTextBufferAppendWtf8(&formed, text);
    PrStringView view = {formed.data, formed.size};
    textLength(view, &length);
    uint32_t name = nameOfText(heap, view, length, textHash(view));
    prTextBufferReset(&formed);
    return name;
}

JsSymbol* jsSymbolCreate(JsHeap* heap, JsString* PR_NULLABLE description) {
    JsSymbol* symbol = static_cast<JsSymbol*>(jsAllocate(heap, JsCellKind_Symbol, sizeof(JsSymbol)));
    symbol->description = description;
    if (heap->freeSymbols.count != 0) {
        symbol->id = heap->freeSymbols.last();
        heap->freeSymbols.pop();
        heap->symbols.data[symbol->id] = symbol;
    } else {
        symbol->id = heap->symbols.count;
        heap->symbols.push(symbol);
    }
    return symbol;
}

bool jsIsWhiteSpace(uint32_t c) {
    if (c == '\t' || c == '\v' || c == '\f' || c == ' ' || c == 0xa0 || c == 0xfeff)
        return true;
    return c >= 0x80 && prUnicodeGeneralCategory(c) == PrUnicodeGeneralCategory_SpaceSeparator;
}

bool jsIsLineTerminator(uint32_t c) {
    return c == '\n' || c == '\r' || c == 0x2028 || c == 0x2029;
}

PrStringView jsTrimText(PrStringView text, bool start, bool end) {
    size_t from = 0;
    size_t to = text.size;
    uint32_t c = 0;
    while (start && from < to) {
        uint32_t size = prWtf8Decode(text, from, &c);
        if (!jsIsWhiteSpace(c) && !jsIsLineTerminator(c))
            break;
        from += size;
    }
    while (end && to > from) {
        size_t at = to - 1;
        while (at > from && (uint8_t(text.data[at]) & 0xc0) == 0x80)
            --at;
        prWtf8Decode(text, at, &c);
        if (!jsIsWhiteSpace(c) && !jsIsLineTerminator(c))
            break;
        to = at;
    }
    return {text.data + from, to - from};
}

bool jsStringIsIndex(const JsString* string, uint32_t* index) {
    const char* units = jsStringBytes(string);
    if (string->length == 0 || string->length > 10 || (string->length > 1 && units[0] == '0'))
        return false;
    uint64_t value = 0;
    for (uint32_t i = 0; i < string->length; ++i) {
        if (units[i] < '0' || units[i] > '9')
            return false;
        value = value * 10 + uint64_t(units[i] - '0');
    }
    if (value >= 0xffffffffull)
        return false;
    *index = uint32_t(value);
    return true;
}

} // namespace pr_impl
