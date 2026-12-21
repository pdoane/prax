// Hyphenation: finding where words break by the tables that the build generates from each language's rules.

#include "pr/text_hyphen.h"
#include "text/src/text_hyphen.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/arena.h"
#include "pr/ascii.h"
#include "pr/search.h"
#include "pr/string_ops.h"
#include "pr/unicode.h"
#include "pr/utf8.h"

#include "text/src/text_hyphen_data.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

namespace {

// The symbols that patterns and words are spelled in: no letter that the rules know, either end of a word, and then
// each letter of the rules, in order of code point.
constexpr uint32_t kSymbolNone = 0;
constexpr uint32_t kSymbolEdge = 1;
constexpr uint32_t kSymbolFirstLetter = 2;

// The deepest that compound parts are split into parts again.
constexpr uint32_t kMaxCompoundDepth = 8;

// The bytes of a word's storage that need no allocation, which hold a word of a few dozen letters.
constexpr size_t kInlineScratch = 4096;

// Returns the symbol of `codePoint` among the letters, or kSymbolNone. A word's ASCII digits read as the edge of a
// word, as libhyphen reads them, since a pattern cannot name one.
uint32_t symbolOf(const TextHyphenator& h, uint32_t codePoint) {
    if (codePoint == '.' || prAsciiIsDigit(prAsciiFromCodePoint(codePoint)))
        return kSymbolEdge;
    if (h.direct != nullptr) {
        uint32_t at = codePoint - h.alphabetFirst;
        return codePoint >= h.alphabetFirst && at < h.alphabetCount ? h.direct[at] : kSymbolNone;
    }
    uint32_t at = partitionPoint(0, h.alphabetCount, [&](uint32_t i) { return h.sorted[i] < codePoint; });
    if (at == h.alphabetCount || h.sorted[at] != codePoint)
        return kSymbolNone;
    return at + kSymbolFirstLetter;
}

// ---------------------------------------------------------------------------------------------------------------------
// Hyphenating

// The storage of one word's hyphenating, which lasts until the word is done: inline for a word of a few dozen letters,
// and from an arena beyond that.
struct Scratch {
    alignas(16) uint8_t inline_[kInlineScratch];
    size_t used = 0;
    Arena overflow{};

    // Returns storage for `count` elements of `T`, uninitialized.
    template <typename T>
    T* PR_NONNULL alloc(uint32_t count) {
        size_t at = alignUp(used, alignof(T));
        size_t size = sizeof(T) * size_t(count);
        if (at + size <= kInlineScratch) {
            used = at + size;
            return reinterpret_cast<T*>(inline_ + at);
        }
        return overflow.alloc<T>(count);
    }

    void reset() { overflow.reset(); }
};

// Finds the places of the `count` letters of `symbols` that the patterns of `level` break at: breaks[t] is set for the
// place after letter t.
void applyLevel(Scratch& scratch, const TextHyphenator& h, const TextHyphenLevel& level, const uint16_t* symbols,
        uint32_t count, bool* breaks) {
    // values[m] is the number before symbol m of the word between its edges.
    uint32_t length = count + 2;
    uint8_t* values = scratch.alloc<uint8_t>(length + 1);
    uint16_t* word = scratch.alloc<uint16_t>(length);
    word[0] = kSymbolEdge;
    for (uint32_t i = 0; i < count; ++i)
        word[i + 1] = symbols[i];
    word[count + 1] = kSymbolEdge;
    for (uint32_t m = 0; m <= length; ++m)
        values[m] = 0;
    for (uint32_t i = 0; i < length; ++i) {
        // The base of the node reached, which is the root's, zero, at the start, and zero for a node with no children
        // after it.
        uint32_t base = 0;
        for (uint32_t j = i; j < length; ++j) {
            uint32_t symbol = word[j];
            uint32_t at = base + symbol;
            if ((j > i && base == 0) || symbol == kSymbolNone || at >= level.count)
                break;
            uint32_t slot = level.slots[at];
            if ((slot & h.symbolMask) != symbol)
                break;
            base = (slot >> h.linkShift) & h.linkMask;
            uint32_t op = slot >> h.opShift;
            if (op == 0)
                continue;
            const TextHyphenOp& o = h.ops[op - 1];
            for (uint32_t k = 0; k < o.count; ++k) {
                uint32_t m = i + o.first + k;
                if (m > length)
                    break;
                uint8_t value = h.values[o.values + k];
                values[m] = value > values[m] ? value : values[m];
            }
        }
    }
    for (uint32_t t = 0; t < count; ++t)
        breaks[t] = t + 1 < count && (values[t + 2] & 1) != 0;
}

// Leaves no break closer than `before` to the start of the part, if `start` is set, and than `after` to its end, if
// `end` is. As libhyphen counts, a part's leading digits do not count toward the start, nor its trailing ones toward
// the end.
void applyMinimums(const uint32_t* letters, uint32_t count, bool* breaks, uint32_t before, uint32_t after, bool start,
        bool end) {
    uint32_t leading = 0;
    while (leading < count && prAsciiIsDigit(prAsciiFromCodePoint(letters[leading])))
        ++leading;
    uint32_t trailing = 0;
    while (trailing < count && prAsciiIsDigit(prAsciiFromCodePoint(letters[count - 1 - trailing])))
        ++trailing;
    for (uint32_t t = 0; t < count; ++t) {
        if (!breaks[t])
            continue;
        uint32_t left = t + 1 > leading ? t + 1 - leading : 0;
        uint32_t right = count - t - 1 > trailing ? count - t - 1 - trailing : 0;
        if ((start && left < before) || (end && right < after))
            breaks[t] = false;
    }
}

// The word being hyphenated, and the bounds on splitting it into compound parts.
struct Hyphenating {
    const TextHyphenator& h;
    Scratch& scratch;
    uint32_t work;          // the letters that may still be split into parts
};

// Hyphenates a word part of `count` letters into `breaks`. `start` is set if the part starts where a compound level
// broke the word, rather than at its start, and `end` if it ends where one broke it.
void hyphenatePart(Hyphenating& g, const uint32_t* letters, const uint16_t* symbols, uint32_t count, bool* breaks,
        bool start, bool end, uint32_t depth) {
    const TextHyphenator& h = g.h;
    if (h.compound) {
        applyLevel(g.scratch, h, h.levels[0], symbols, count, breaks);
        bool split = false;
        for (uint32_t t = 0; t < count; ++t)
            split = split || breaks[t];
        if (split && depth < kMaxCompoundDepth && g.work >= count) {
            g.work -= count;
            // Each part between the breaks of the compound level is hyphenated again, as a word whose ends are the
            // word's where they are, and the compound level's breaks stay.
            bool* boundaries = g.scratch.alloc<bool>(count);
            for (uint32_t t = 0; t < count; ++t)
                boundaries[t] = breaks[t];
            uint32_t first = 0;
            for (uint32_t t = 0; t < count; ++t) {
                bool boundary = boundaries[t];
                if (!boundary && t + 1 != count)
                    continue;
                hyphenatePart(g, letters + first, symbols + first, t + 1 - first, breaks + first,
                    first == 0 ? start : true, boundary ? true : end, depth + 1);
                breaks[t] = boundary;
                first = t + 1;
            }
            return;
        }
        if (split)
            return;
    }
    applyLevel(g.scratch, h, h.levels[1], symbols, count, breaks);
    if (h.compound)
        applyMinimums(letters, count, breaks, h.compoundBefore, h.compoundAfter, start, end);
}

// Clears the breaks next to the strings next to which no word breaks.
void applyNoHyphen(const TextHyphenator& h, const uint32_t* letters, uint32_t count, bool* breaks) {
    uint32_t begin = 0;
    for (uint32_t s = 0; s < h.noHyphenEndCount; ++s) {
        uint32_t end = h.noHyphenEnds[s];
        uint32_t size = end - begin;
        const uint32_t* string = h.noHyphen + begin;
        begin = end;
        if (size == 0)
            continue;
        for (uint32_t k = 0; k + size <= count; ++k) {
            if (prMemCompare(letters + k, string, size * sizeof(uint32_t)) != 0)
                continue;
            breaks[k + size - 1] = false;
            if (k > 0)
                breaks[k - 1] = false;
        }
    }
}

// Returns the exception of the word of `count` lowercase code points, or null.
const TextHyphenException* PR_NULLABLE findException(Scratch& scratch, const TextHyphenator& h, const uint32_t* lower,
        uint32_t count) {
    if (h.exceptionCount == 0)
        return nullptr;
    char* bytes = scratch.alloc<char>(count * kPrUtf8MaxBytes);
    uint32_t size = 0;
    for (uint32_t i = 0; i < count; ++i)
        size += prUtf8Encode(lower[i], bytes + size);
    const char* base = h.text;
    uint32_t at = partitionPoint(0, h.exceptionCount, [&](uint32_t i) {
        const TextHyphenException& e = h.exceptions[i];
        return prStringCompare(PrStringView{base + e.text, e.size}, PrStringView{bytes, size}) < 0;
    });
    // The last of equal exceptions wins.
    uint32_t found = at;
    while (found < h.exceptionCount) {
        const TextHyphenException& e = h.exceptions[found];
        if (prStringCompare(PrStringView{base + e.text, e.size}, PrStringView{bytes, size}) != 0)
            break;
        ++found;
    }
    return found > at ? &h.exceptions[found - 1] : nullptr;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

uint32_t prTextHyphenatorBefore(const PrTextHyphenator* hyphenator) {
    return hyphenator->before;
}

uint32_t prTextHyphenatorAfter(const PrTextHyphenator* hyphenator) {
    return hyphenator->after;
}

bool prTextHyphenatorCapitalized(const PrTextHyphenator* hyphenator) {
    return hyphenator->capitalized;
}

uint32_t prTextHyphenatorFind(const PrTextHyphenator* hyphenator, const uint32_t* word, uint32_t count,
        uint32_t before, uint32_t after, uint32_t* out) {
    const TextHyphenator& h = *hyphenator;
    if (count < 2)
        return 0;
    before = before != 0 ? before : h.before;
    after = after != 0 ? after : h.after;
    Scratch scratch;
    uint32_t* lower = scratch.alloc<uint32_t>(count);
    uint16_t* symbols = scratch.alloc<uint16_t>(count);
    bool* breaks = scratch.alloc<bool>(count);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t mapped[3];
        bool single = prUnicodeLowercase(word[i], mapped) == 1;
        lower[i] = single ? mapped[0] : word[i];
        symbols[i] = uint16_t(single ? symbolOf(h, mapped[0]) : kSymbolNone);
        breaks[i] = false;
    }
    if (const TextHyphenException* e = findException(scratch, h, lower, count)) {
        for (uint32_t i = 0; i < e->breakCount; ++i)
            breaks[h.breaks[e->breaks + i] - 1] = true;
    } else {
        Hyphenating g{.h = h, .scratch = scratch, .work = kMaxCompoundDepth * (count + 64)};
        hyphenatePart(g, lower, symbols, count, breaks, false, false, 0);
    }
    applyMinimums(lower, count, breaks, before, after, true, true);
    applyNoHyphen(h, lower, count, breaks);
    uint32_t found = 0;
    for (uint32_t t = 0; t + 1 < count; ++t) {
        if (breaks[t])
            out[found++] = t + 1;
    }
    scratch.reset();
    return found;
}

const PrTextHyphenator* PR_NULLABLE prTextHyphenatorFromLocale(PrLocale locale) {
    PrLanguage language = prLocaleLanguage(locale);
    if (language == PrLanguage_None)
        return nullptr;
    PrStringView subtag = prLanguageSubtag(language);
    PrScript script = prLocaleScript(locale);
    PrRegion region = prLocaleRegion(locale);
    // The locale of the same language whose script and region match, the region counting for more.
    const PrTextHyphenator* best = nullptr;
    int bestScore = -1;
    for (uint32_t i = 0; i < kTextHyphenDefaultCount; ++i) {
        const TextHyphenDefault& d = kTextHyphenDefaults[i];
        if (d.language != subtag)
            continue;
        PrScript s = d.script;
        PrRegion r = d.region;
        if ((s != PrScript_Zzzz && s != script) || (r != PrRegion_None && r != region))
            continue;
        int score = (r != PrRegion_None ? 2 : 0) + (s != PrScript_Zzzz ? 1 : 0);
        if (score > bestScore) {
            best = d.hyphenator;
            bestScore = score;
        }
    }
    return best;
}

const PrTextHyphenator* PR_NULLABLE prTextHyphenatorFromTag(PrStringView tag) {
    for (uint32_t i = 0; i < kTextHyphenBuiltInCount; ++i) {
        if (prAsciiEqualsFold(kTextHyphenBuiltIns[i].tag, tag))
            return kTextHyphenBuiltIns[i].hyphenator;
    }
    return nullptr;
}

uint32_t prTextHyphenBuiltInCount(void) {
    return kTextHyphenBuiltInCount;
}

PrStringView prTextHyphenBuiltInTag(uint32_t index) {
    return index < kTextHyphenBuiltInCount ? kTextHyphenBuiltIns[index].tag : PrStringView{};
}

PR_ASSUME_NONNULL_END
