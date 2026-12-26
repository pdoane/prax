// Strings compared by the Unicode Collation Algorithm (UTS #10): each string in NFD, mapped to collation elements by
// the locale's tailoring and then by CLDR's root collation, its contractions matched contiguously and then across
// unblocked non-starters, and the elements' weights compared level by level. A comparison starts after the prefix that
// the strings share, where the weights after it are those that the whole strings give, and weighs each string's
// characters as far as its primary weights need them, into the collator's buffers.

#include "pr/intl_collator.h"
#include "intl/src/intl_collator.h"

#include "pr/alloc.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/search.h"
#include "pr/string_ops.h"
#include "pr/unicode.h"
#include "pr/unicode_normalization.h"
#include "pr/utf8.h"

#include "intl/src/intl.h"
#include "intl/src/intl_collation_data.h"
#include "intl/src/intl_collation_root_data.h"

namespace pr_impl {
namespace {

// A collation element's weights: a 32-bit primary weight, and 16-bit secondary and tertiary weights, the tertiary's
// upper bits its case: lower, mixed or upper.
struct Element {
    uint32_t primary;
    uint16_t secondary;
    uint16_t tertiary;
};

constexpr uint16_t kUpper = 0x8000;
constexpr uint32_t kCaseShift = 14;
constexpr uint16_t kTertiaryMask = 0x3fff;

constexpr uint16_t kCommonSecondary = kIntlCollationCommonSecondary;
constexpr uint16_t kCommonTertiary = kIntlCollationCommonTertiary;

// The noncharacter that separates parts of a string that weigh one after the other, as a last and a first name do.
constexpr uint32_t kSeparator = 0xfffe;

// Returns an element of the root collation's table.
Element rootElement(uint32_t packed) {
    uint32_t t = packed & kIntlCollationTertiaryMask;
    // The tertiary weights of uppercase letters (UTS #10, "Tertiary Weight Table").
    bool upper = (t >= 0x08 && t <= 0x0c) || t == 0x1d;
    return {
        .primary = (packed >> kIntlCollationPrimaryShift) << 16,
        .secondary = kIntlCollationSecondaries[packed >> kIntlCollationSecondaryShift & kIntlCollationSecondaryMask],
        .tertiary = uint16_t(kIntlCollationTertiaries[t] | (upper ? kUpper : 0)),
    };
}

// Appends the elements of a root value that is not a contraction's, each implicit weight's two elements as one.
void appendRootValue(uint32_t value, RawArray<Element>* out) {
    if ((value & kIntlCollationIndirect) == 0) {
        out->push(rootElement(value));
        return;
    }
    const uint32_t* run = kIntlCollationElements + ((value & ~kIntlCollationIndirect) >> kIntlCollationOffsetShift);
    uint32_t length = value & kIntlCollationLengthMask;
    for (uint32_t i = 0; i < length; ++i) {
        Element e = rootElement(run[i]);
        uint32_t base = e.primary >> 16;
        if (base >= 0xfb00 && base <= 0xfbff && e.secondary != 0 && i + 1 < length) {
            Element second = rootElement(run[i + 1]);
            if (second.primary != 0 && second.secondary == 0 && second.tertiary == 0) {
                e.primary |= second.primary >> 16;
                ++i;
            }
        }
        out->push(e);
    }
}

// Returns the implicit weight of a character that the collation does not list (UTS #10, "Implicit Weights"), its two
// elements as one.
Element implicitElement(uint32_t codePoint) {
    uint32_t primary = 0xfbc0 + (codePoint >> 15);
    uint32_t second = (codePoint & 0x7fff) | 0x8000;
    uint32_t i = partitionPoint(0, kIntlCollationImplicitCount,
        [&](uint32_t k) { return kIntlCollationImplicits[k].last < codePoint; });
    if (i < kIntlCollationImplicitCount && kIntlCollationImplicits[i].first <= codePoint) {
        const IntlCollationImplicit& range = kIntlCollationImplicits[i];
        primary = range.han ? range.base + (codePoint >> 15) : range.base;
        if (!range.han)
            second = (codePoint - range.offset) | 0x8000;
    }
    return {.primary = primary << 16 | second, .secondary = kCommonSecondary, .tertiary = kCommonTertiary};
}

// A table of characters' values: the root's or a tailoring's, whose values and blocks have their own forms.
struct Table {
    const IntlTailoring* PR_NULLABLE tailoring;

    // Returns the value of a character in the tailoring, or 0 if it lists none.
    uint32_t tailored(uint32_t codePoint) const {
        uint32_t offset = codePoint - tailoring->first;
        uint32_t block = offset / kIntlTailoredBlockSize;
        if (codePoint >= tailoring->first && block < tailoring->blockCount) {
            uint32_t value =
                tailoring->leaves[tailoring->blocks[block] * kIntlTailoredBlockSize + offset % kIntlTailoredBlockSize];
            if (value != 0)
                return value;
        }
        const IntlTailoredRanks* PR_NULLABLE ranks = tailoring->ranks;
        if (ranks == nullptr || codePoint < ranks->first)
            return 0;
        offset = codePoint - ranks->first;
        block = offset / kIntlTailoredBlockSize;
        if (block >= ranks->blockCount)
            return 0;
        uint32_t leaf = ranks->blocks[block];
        uint32_t place = offset % kIntlTailoredBlockSize;
        uint32_t rank = ranks->leaves[leaf * kIntlTailoredBlockSize + place];
        if (ranks->high != nullptr)
            rank |= (ranks->high[leaf] >> place & 1) << 16;
        // The value of an element of the common secondary and tertiary weights is its primary weight shifted down by
        // one.
        return rank != 0 ? (ranks->lower + ranks->step * rank) >> 1 : 0;
    }

    // Returns a character's block of contractions, or null if its value names none.
    const uint32_t* PR_NULLABLE contractions(uint32_t value) const {
        if (tailoring == nullptr) {
            constexpr uint32_t kContraction = kIntlCollationIndirect | kIntlCollationContraction;
            return (value & kContraction) == kContraction ? kIntlCollationContractions + (value & ~kContraction) : nullptr;
        }
        if ((value & kIntlTailoredIndirect) == 0 || (value & kIntlTailoredKind) != kIntlTailoredContraction)
            return nullptr;
        return tailoring->pool + (value & kIntlTailoredOffsetMask);
    }

    // Appends the elements of a value that names no block, of `codePoint`.
    void append(uint32_t codePoint, uint32_t value, RawArray<Element>* out) const {
        if (tailoring == nullptr) {
            if (value == 0)
                out->push(implicitElement(codePoint));
            else
                appendRootValue(value, out);
            return;
        }
        if ((value & kIntlTailoredIndirect) == 0) {
            out->push({.primary = value << 1, .secondary = kCommonSecondary, .tertiary = kCommonTertiary});
            return;
        }
        const uint64_t* run = tailoring->elements + ((value & kIntlTailoredOffsetMask) >> kIntlTailoredOffsetShift);
        for (uint32_t i = 0; i < (value & kIntlTailoredLengthMask); ++i)
            out->push({
                .primary = uint32_t(run[i] >> 32),
                .secondary = uint16_t(run[i] >> 16),
                .tertiary = uint16_t(run[i]),
            });
    }
};

// Returns the value of the entry of `block` whose code points are `points`, or 0 if there is none.
uint32_t entryValue(const uint32_t* block, const uint32_t* points, uint32_t count) {
    const uint32_t* entry = block + 2;
    for (uint32_t i = 0; i < block[1]; ++i) {
        uint32_t length = entry[0];
        if (length == count && prMemEquals(entry + 1, points, count * sizeof(uint32_t)))
            return entry[1 + length];
        entry += length + 2;
    }
    return 0;
}

// Returns the value of a character after the characters before it: the value of the longest prefix of its block of
// prefixes that they end with, or the block's first value.
uint32_t prefixValue(const uint32_t* block, const RawArray<uint32_t>& text, uint32_t at) {
    const uint32_t* entry = block + 2;
    for (uint32_t i = 0; i < block[1]; ++i) {
        uint32_t length = entry[0];
        bool matches = length <= at;
        for (uint32_t k = 0; matches && k < length; ++k)
            matches = text.data[at - 1 - k] == entry[1 + k];
        if (matches)
            return entry[1 + length];
        entry += length + 2;
    }
    return block[0];
}

// A collation element's weights at each level that a comparison weighs.
struct Weights {
    uint32_t primary;
    uint32_t secondary;
    uint32_t tertiary;
    uint32_t quaternary;
    uint32_t caseBits;
};

// A string as a comparison weighs it: its code points in NFD, which the reader reads as the weighing needs them, and
// the weights of the elements of those weighed. The code points start with those of the context before the comparison's
// start, which are not weighed.
struct Side {
    PrUnicodeNfdReader reader;
    RawArray<uint32_t> text;
    uint32_t weighed;           // the code points weighed, or of the context
    bool ended;                 // whether the reader has read every code point
    bool afterVariable;         // whether the last element that is not ignorable was variable, and shifted
    RawArray<Weights> weights;
    uint32_t primaryAt;         // the next weights whose primary weight the comparison reads
};

// What a collator compares with: its options, resolved, its tailoring, the primary weights of the digits by their
// values, the ASCII code points after which a comparison may not start, by bit, and the buffers of its comparisons. The
// weights of the characters below kFastLatinEnd, for a comparison of strings made only of the characters that it holds,
// at the primary, secondary and tertiary levels alone, as no variable character is shifted. Each character's weights
// are those of its NFD on its own, at most kFastLatinWeights of them. The table holds no character that a string's
// context may weigh otherwise: one that a prefix of the tailoring follows, one whose elements are more than it holds,
// and one that begins a contraction that a character of the table may continue.
constexpr uint32_t kFastLatinEnd = 0x180;
constexpr uint32_t kFastLatinWeights = 3;
constexpr uint8_t kFastLatinAbsent = 0xff;
constexpr uint8_t kFastLatinContracting = 0x80;    // a count's flag of a contracting character (FastLatin)

// An element's weights at the levels that the fast comparisons weigh: its case level's weight is its case plus one
// where it has a primary weight, and zero otherwise.
struct FastWeight {
    uint32_t primary;
    uint32_t secondary;
    uint32_t tertiary;
    uint32_t caseWeight;
};

// Returns the fast comparisons' weights of an element's weights.
FastWeight fastWeightOf(const Weights& w) {
    return {
        .primary = w.primary,
        .secondary = w.secondary,
        .tertiary = w.tertiary,
        .caseWeight = w.primary != 0 ? w.caseBits + 1 : 0,
    };
}

// The slots past the characters' that hold the weights of contracting characters (FastLatin).
constexpr uint32_t kFastSlots = 64;

// The weights of the characters below kFastLatinEnd, each held or absent, and of the contracting ones in slots past
// theirs. A contracting character's contractions are each of it and one character of the table: it weighs as the
// contraction of the character after it, where that continues one, and as itself otherwise. Its count is
// kFastLatinContracting, and its weights are in the slots from `slotFirst`: its own, and then each contraction's, whose
// continuation is `continuations` of the slot. A character after it whose NFD begins with a continuation but is not
// that, such as a precomposed letter, leaves the comparison to the elements. `firsts` is each character's NFD's first
// code point.
struct FastLatin {
    uint8_t counts[kFastLatinEnd + kFastSlots];
    FastWeight weights[kFastLatinEnd + kFastSlots][kFastLatinWeights];
    uint8_t slotFirst[kFastLatinEnd];
    uint8_t slotCount[kFastLatinEnd];
    uint16_t continuations[kFastSlots];
    uint16_t firsts[kFastLatinEnd];
    uint32_t slotTotal;
    bool asciiHeld;     // whether the table holds every ASCII character
};

// The weights of the characters that no context changes, at the primary, secondary and tertiary levels, as a cache of
// the characters that comparisons met: each code point plus one, or zero where the slot is empty, and the weights of
// its NFD alone, at most kHeldWeights of them, or kHeldAbsent if its context may change them (heldEntry).
constexpr uint32_t kHeldSlots = 512;
constexpr uint32_t kHeldWeights = 3;
constexpr uint8_t kHeldStarter = 0xff;      // more than any combining class (HeldEntry)
constexpr uint8_t kHeldAbsent = 0xff;

// A prefixed character's weights are those of its value after the code points before it (heldPrefixed), which a reader
// tracks by the last of each character's NFD that the cache holds: at most kHeldContext of them.
constexpr uint32_t kHeldContext = 2;

struct HeldEntry {
    uint32_t key;
    uint8_t count;
    bool alone;       // whether its NFD is itself and begins no contraction, so that no character after it changes it
    bool prefixed;    // whether a prefix of the tailoring precedes it, which the code points before it choose
    bool contracting; // whether it begins contractions, which the code points after it choose (heldContracted)
    uint8_t tailCount;
    uint32_t tail[kHeldContext];  // the last code points of its NFD, the last first
    uint32_t first;               // the first code point of its NFD
    uint8_t combining;            // its combining class where it is a mark of its own, and kHeldStarter otherwise
    uint8_t markFloor;            // the least combining class of a mark after it that weighs alone: that of the last
                                  // code point of its NFD, or kHeldStarter where a contraction that its NFD begins may
                                  // take the mark (UTS #10, S2.1)
    FastWeight weights[kHeldWeights];
};

// The weights of a prefixed character after the code points before it, as heldPrefixed gives them: the character, the
// context's code points and their count, and its weights, or kHeldAbsent.
constexpr uint32_t kPrefixedSlots = 256;

struct PrefixedEntry {
    uint32_t codePoint;     // plus one, or zero where the slot is empty
    uint32_t context[kHeldContext];
    uint32_t contextCount;
    uint32_t count;
    FastWeight weights[kHeldWeights];
};

// The weights of a contracting character with the code points after it that its longest contraction there continues it
// with, as heldContracted gives them: the character, the continuation and its length, and its weights, or kHeldAbsent.
constexpr uint32_t kContractedSlots = 256;
constexpr uint32_t kContractedLength = 3;

struct ContractedEntry {
    uint32_t codePoint;     // plus one, or zero where the slot is empty
    uint32_t continuation[kContractedLength];
    uint32_t length;
    uint32_t count;
    FastWeight weights[kHeldWeights];
};

struct HeldCache {
    HeldEntry entries[kHeldSlots];
    PrefixedEntry prefixed[kPrefixedSlots];
    ContractedEntry contracted[kContractedSlots];
    Side side;              // the weighing of one character
    FastWeight digitZero;   // the weights of the element of the digit zero that begins a run of digits that a numeric
                            // comparison reads as its number, whose other elements have its secondary and tertiary
                            // weights
};

struct Comparer {
    PrIntlCollatorOptions options;
    const IntlTailoring* PR_NULLABLE tailoring;
    bool backwards;
    uint32_t digits[10];
    uint64_t unsafe[2];
    Side sides[2];
    RawArray<uint32_t> rest;
    RawArray<Element> elements;
    RawArray<Element> single;
    RawArray<uint32_t> backward[2];     // the secondary weights of each string, which the fast comparisons weigh from
                                        // the end

    // The table of fast comparisons, which the first comparison makes, or null where the options weigh what it does not
    // hold.
    FastLatin* PR_NULLABLE fast;
    bool fastMade;

    // The cache of the characters that no context changes, which the first comparison of characters past the table
    // makes, or null where the options weigh what it does not hold.
    HeldCache* PR_NULLABLE held;
};

// Returns the value of a character, after the code points of `text` before `at`, and its table.
uint32_t valueOf(const Comparer& c, const RawArray<uint32_t>& text, uint32_t at, Table* table) {
    uint32_t codePoint = text.data[at];
    uint32_t value = 0;
    if (c.tailoring != nullptr && (value = Table{c.tailoring}.tailored(codePoint)) != 0) {
        table->tailoring = c.tailoring;
        if ((value & kIntlTailoredIndirect) != 0 && (value & kIntlTailoredKind) == kIntlTailoredPrefix)
            value = prefixValue(c.tailoring->pool + (value & kIntlTailoredOffsetMask), text, at);
        return value;
    }
    table->tailoring = nullptr;
    return intlCollationValue(codePoint);
}

// Returns the value of a decimal digit, or -1 if `codePoint` is none: a digit's value is the digit whose primary weight
// its one element has.
int32_t digitValue(Comparer& c, uint32_t codePoint) {
    if (codePoint - '0' < 10)
        return int32_t(codePoint - '0');
    if (codePoint < 0x80 || prUnicodeGeneralCategory(codePoint) != PrUnicodeGeneralCategory_DecimalNumber)
        return -1;
    // The digit's value alone: after no prefix, and in no contraction.
    Table table = {};
    uint32_t value = 0;
    if (c.tailoring != nullptr && (value = Table{c.tailoring}.tailored(codePoint)) != 0)
        table.tailoring = c.tailoring;
    else
        value = intlCollationValue(codePoint);
    if (table.tailoring != nullptr && (value & kIntlTailoredIndirect) != 0 &&
            (value & kIntlTailoredKind) == kIntlTailoredPrefix)
        value = c.tailoring->pool[value & kIntlTailoredOffsetMask];
    if (const uint32_t* contractions = table.contractions(value))
        value = contractions[0];
    c.single.count = 0;
    table.append(codePoint, value, &c.single);
    int32_t digit = -1;
    for (uint32_t d = 0; c.single.count == 1 && d < 10; ++d) {
        if (c.single.data[0].primary == c.digits[d])
            digit = int32_t(d);
    }
    return digit;
}

// Returns a primary weight moved as the tailoring's reordering moves it.
uint32_t reordered(const IntlTailoring* PR_NULLABLE tailoring, uint32_t primary) {
    if (tailoring == nullptr)
        return primary;
    for (uint32_t i = 0; i < tailoring->reorderCount; ++i) {
        const IntlCollationReorder& r = tailoring->reorders[i];
        if (primary < r.first)
            break;
        if (primary < r.end)
            return primary + r.delta;
    }
    return primary;
}

// Appends the weights of `element` to the side: its primary weight reordered, a variable element and the ignorables
// after it shifted if the alternate is (UTS #10, "Variable Weighting"), and its case before its tertiary weight if the
// case first orders case.
void pushWeights(const Comparer& c, Side* side, const Element& e) {
    const PrIntlCollatorOptions& options = c.options;
    uint32_t primary = reordered(c.tailoring, e.primary);
    Weights w = {.primary = primary, .secondary = e.secondary, .tertiary = uint32_t(e.tertiary & kTertiaryMask)};
    bool ignorable = e.primary == 0 && e.secondary == 0 && e.tertiary == 0;
    bool variable = e.primary >= kIntlCollationFirstVariable && e.primary <= kIntlCollationLastVariable;
    bool shifted = options.alternate == PrIntlCollationAlternate_Shifted;
    if (shifted && variable) {
        w = {.quaternary = primary};
        side->afterVariable = true;
    } else if (shifted && e.primary == 0 && !ignorable && side->afterVariable) {
        w = {};
    } else if (!ignorable) {
        w.quaternary = 0xffffffff;
        if (e.primary != 0)
            side->afterVariable = false;
    }
    // The case's order: lower, mixed and upper, or the reverse where uppercase is first.
    uint32_t caseValue = uint32_t(e.tertiary) >> kCaseShift;
    w.caseBits = options.caseFirst == PrCaseFirst_Upper ? 2 - caseValue : caseValue;
    if ((options.caseFirst == PrCaseFirst_Upper || options.caseFirst == PrCaseFirst_Lower) && w.tertiary != 0)
        w.tertiary |= uint32_t(w.caseBits + 1) << 16;
    side->weights.push(w);
}

// Reads code points until the side holds `count`, and returns whether it does.
bool fill(Side* side, uint32_t count) {
    while (side->text.count < count && !side->ended) {
        uint32_t codePoint = 0;
        if (prUnicodeNfdReaderNext(&side->reader, &codePoint))
            side->text.push(codePoint);
        else
            side->ended = true;
    }
    return side->text.count >= count;
}

// Weighs the side's next character: its longest contraction, and then the unblocked non-starters after it that extend
// it (UTS #10, S2.1), or a run of decimal digits as its number if the options are numeric. Returns false at the end.
bool weighNext(Comparer& c, Side* side) {
    uint32_t i = side->weighed;
    if (!fill(side, i + 1))
        return false;
    RawArray<uint32_t>& text = side->text;
    uint32_t codePoint = text.data[i];
    if (c.options.numeric == PrCollationNumeric_On && digitValue(c, codePoint) >= 0) {
        // The run as the element of the digit zero, an element of the number of its digits past its leading zeros, and
        // an element of each of those digits: of the digit zero alone if they are all zeros.
        uint32_t end = i;
        uint32_t first = UINT32_MAX;
        for (int32_t digit; fill(side, end + 1) && (digit = digitValue(c, text.data[end])) >= 0; ++end) {
            if (digit != 0 && first == UINT32_MAX)
                first = end;
        }
        Element e = {.primary = c.digits[0], .secondary = kCommonSecondary, .tertiary = kCommonTertiary};
        pushWeights(c, side, e);
        e.primary = first == UINT32_MAX ? 1 : end - first;
        pushWeights(c, side, e);
        if (first == UINT32_MAX) {
            e.primary = 1;
            pushWeights(c, side, e);
        }
        for (uint32_t k = first; k < end; ++k) {
            e.primary = uint32_t(digitValue(c, text.data[k])) + 1;
            pushWeights(c, side, e);
        }
        side->weighed = end;
        return true;
    }
    Table table = {};
    uint32_t value = valueOf(c, text, i, &table);
    uint32_t next = i + 1;
    if (const uint32_t* contractions = table.contractions(value)) {
        value = contractions[0];
        c.rest.count = 0;
        // The longest contraction that the characters after this one continue, which the block lists first.
        const uint32_t* entry = contractions + 2;
        for (uint32_t k = 0; k < contractions[1]; ++k) {
            uint32_t length = entry[0];
            if (fill(side, next + length) && prMemEquals(entry + 1, text.data + next, length * sizeof(uint32_t))) {
                value = entry[1 + length];
                c.rest.append(entry + 1, length);
                next += length;
                break;
            }
            entry += length + 2;
        }
        // Each non-starter after it that no character between blocks, and that extends the contraction.
        uint8_t skipped = 0;
        for (uint32_t j = next; fill(side, j + 1);) {
            uint8_t combining = prUnicodeCombiningClass(text.data[j]);
            if (combining == 0)
                break;
            if (combining != skipped) {
                c.rest.push(text.data[j]);
                uint32_t extended = entryValue(contractions, c.rest.data, c.rest.count);
                if (extended != 0) {
                    value = extended;
                    text.erase(j);
                    continue;
                }
                --c.rest.count;
            }
            skipped = combining;
            ++j;
        }
    }
    c.elements.count = 0;
    table.append(codePoint, value, &c.elements);
    for (const Element& e : c.elements.span())
        pushWeights(c, side, e);
    side->weighed = next;
    return true;
}

// Returns the side's next primary weight that is not zero, weighing its characters as it needs, or zero at its end.
uint32_t nextPrimary(Comparer& c, Side* side) {
    for (;;) {
        while (side->primaryAt < side->weights.count) {
            uint32_t primary = side->weights.data[side->primaryAt++].primary;
            if (primary != 0)
                return primary;
        }
        if (!weighNext(c, side))
            return 0;
    }
}

// Reads the weights of a level in the order that the level weighs them: forward, or backward in each of the parts that
// U+FFFE separates, the parts and the separators between them being in their order still (UTS #10, S3.6).
struct LevelReader {
    const RawArray<Weights>& weights;
    bool backwards;
    uint32_t next;          // forward: the next weights
    uint32_t start;         // backward: the start and the end of the part, whose weights from `next` on are read
    uint32_t end;

    LevelReader(const RawArray<Weights>& list, bool isBackward) :
            weights(list), backwards(isBackward), next(0), start(0), end(0) {
        if (backwards)
            open(0);
    }

    // Starts the part at `from`.
    void open(uint32_t from) {
        start = from;
        end = from;
        while (end < weights.count && weights.data[end].primary != kIntlCollationSeparator)
            ++end;
        next = end;
    }

    // Returns the next weight that is not zero, or zero at the end.
    template <typename Weight>
    uint32_t read(Weight weight) {
        for (;;) {
            uint32_t at = next;
            if (!backwards && next < weights.count) {
                ++next;
            } else if (backwards && next > start) {
                at = --next;
            } else if (backwards && end < weights.count) {
                at = end;
                open(end + 1);
            } else {
                return 0;
            }
            if (uint32_t value = weight(weights.data[at]))
                return value;
        }
    }
};

// Compares the non-zero weights of a level, backward if `backwards`.
template <typename Weight>
int compareLevel(const RawArray<Weights>& a, const RawArray<Weights>& b, bool backwards, Weight weight) {
    LevelReader x(a, backwards);
    LevelReader y(b, backwards);
    for (;;) {
        uint32_t p = x.read(weight);
        uint32_t q = y.read(weight);
        if (p != q)
            return p < q ? -1 : 1;
        if (p == 0)
            return 0;
    }
}

// Compares the code points of `a` and `b` in NFD, U+FFFE before every other.
int compareIdentical(PrStringView a, PrStringView b) {
    PrUnicodeNfdReader x;
    PrUnicodeNfdReader y;
    prUnicodeNfdReaderStart(&x, a);
    prUnicodeNfdReaderStart(&y, b);
    for (;;) {
        uint32_t p = 0;
        uint32_t q = 0;
        bool more = prUnicodeNfdReaderNext(&x, &p);
        if (more != prUnicodeNfdReaderNext(&y, &q))
            return more ? 1 : -1;
        if (!more)
            return 0;
        if (p != q)
            return p == kSeparator || (q != kSeparator && p < q) ? -1 : 1;
    }
}

bool isContinuation(PrStringView text, size_t at) {
    return at < text.size && (uint8_t(text.data[at]) & 0xc0) == 0x80;
}

// Returns where a comparison of `a` and `b`, the same before `common`, may start: a boundary before which the code
// points that a character's prefix may read are ASCII, the last of them a code point that no contraction continues
// past, a digit if the options are numeric, or a variable character if the alternate is shifted, so that the weights
// after it are those that the whole strings give. A secondary level weighed from the end starts at the start.
size_t startOf(const Comparer& c, PrStringView a, PrStringView b, size_t common, uint32_t context) {
    if (c.backwards)
        return 0;
    for (;;) {
        while (common > 0 && (isContinuation(a, common) || isContinuation(b, common)))
            --common;
        if (common < context)
            return 0;
        bool safe = true;
        for (uint32_t k = 1; safe && k <= context; ++k)
            safe = uint8_t(a.data[common - k]) < 0x80;
        uint8_t last = uint8_t(a.data[common - 1]);
        if (safe && (c.unsafe[last >> 6] >> (last & 63) & 1) == 0)
            return common;
        --common;
    }
}

// Starts weighing `text` from `start`, after the `context` code points before it.
void startSide(Side* side, PrStringView text, size_t start, uint32_t context) {
    prUnicodeNfdReaderStart(&side->reader, prStringFrom(text, start));
    side->text.count = 0;
    for (uint32_t k = context; k > 0; --k)
        side->text.push(uint8_t(text.data[start - k]));
    side->weighed = context;
    side->ended = false;
    side->afterVariable = false;
    side->weights.count = 0;
    side->primaryAt = 0;
}

// Returns the code point of the character at byte `*at` of `text`, which it passes, if it is below kFastLatinEnd and in
// one or two bytes, or kFastLatinEnd for any other.
uint32_t fastCharacter(PrStringView text, size_t* at) {
    uint8_t lead = uint8_t(text.data[*at]);
    if (lead < 0x80) {
        ++*at;
        return lead;
    }
    if ((lead & 0xe0) == 0xc0 && *at + 1 < text.size && (uint8_t(text.data[*at + 1]) & 0xc0) == 0x80) {
        uint32_t codePoint = uint32_t(lead & 0x1f) << 6 | (uint8_t(text.data[*at + 1]) & 0x3f);
        *at += 2;
        return codePoint < kFastLatinEnd ? codePoint : kFastLatinEnd;
    }
    return kFastLatinEnd;
}

// Returns whether the table holds every character of `text`. Where it holds every ASCII character, a run of eight ASCII
// bytes is held at once.
bool fastHolds(const FastLatin& fast, PrStringView text) {
    for (size_t at = 0; at < text.size;) {
        if (fast.asciiHeld && text.size - at >= 8) {
            uint64_t word = 0;
            prMemCopy(&word, text.data + at, 8);
            if ((word & 0x8080808080808080ull) == 0) {
                at += 8;
                continue;
            }
        }
        uint32_t codePoint = fastCharacter(text, &at);
        if (codePoint == kFastLatinEnd || fast.counts[codePoint] == kFastLatinAbsent)
            return false;
    }
    return true;
}

// A weight that no level has, which a reader returns for a character that the table does not hold.
constexpr uint32_t kFastUnheld = UINT32_MAX;

// Reads the weights of one level of a string by the table.
struct FastReader {
    const FastLatin& fast;
    PrStringView text;
    size_t at;
    uint32_t codePoint;     // the character being read, or a contracting character's slot past kFastLatinEnd
    uint32_t next;

    // Returns the next weight of the level that is not zero, zero at the end, or kFastUnheld at a character that the
    // table does not hold.
    template <uint32_t FastWeight::*Level>
    uint32_t weight() {
        for (;;) {
            while (next < fast.counts[codePoint]) {
                uint32_t value = fast.weights[codePoint][next++].*Level;
                if (value != 0)
                    return value;
            }
            if (at == text.size)
                return 0;
            codePoint = fastCharacter(text, &at);
            if (codePoint == kFastLatinEnd)
                return kFastUnheld;
            if (fast.counts[codePoint] >= kFastLatinContracting &&
                    (fast.counts[codePoint] == kFastLatinAbsent || !contract()))
                return kFastUnheld;
            next = 0;
        }
    }

    // Reads `codePoint`, a contracting character, as the contraction that the character after it continues, if any, and
    // as itself otherwise, by its slot. Returns false where that character's NFD begins with a continuation but is not
    // the continuation itself.
    PR_NOINLINE bool contract() {
        uint32_t first = fast.slotFirst[codePoint];
        uint32_t count = fast.slotCount[codePoint];
        uint32_t slot = first;
        if (at < text.size) {
            size_t after = at;
            uint32_t following = fastCharacter(text, &after);
            uint32_t begins = following < kFastLatinEnd ? fast.firsts[following] : kFastLatinEnd;
            for (uint32_t k = 1; k < count; ++k) {
                if (fast.continuations[first + k] != begins)
                    continue;
                if (begins != following)
                    return false;
                slot = first + k;
                at = after;
                break;
            }
        }
        codePoint = kFastLatinEnd + slot;
        return true;
    }

    // Returns whether the table holds the character after the ones read, or the string ends.
    bool holdsNext() const {
        size_t after = at;
        if (after == text.size)
            return true;
        uint32_t following = fastCharacter(text, &after);
        return following != kFastLatinEnd && fast.counts[following] != kFastLatinAbsent;
    }
};

// Returns the comparison of a level of two strings, or kFastUnheld if it reaches a character that the table does not
// hold, or decides before a character that it does not hold, which a contraction may join to the characters before it.
template <uint32_t FastWeight::*Level>
int64_t fastLevel(const FastLatin& fast, PrStringView a, PrStringView b) {
    FastReader x = {fast, a, 0, 0, kFastLatinAbsent};
    FastReader y = {fast, b, 0, 0, kFastLatinAbsent};
    // The readers start past every weight of a character, kFastLatinAbsent being more than any count.
    for (;;) {
        uint32_t p = x.weight<Level>();
        uint32_t q = y.weight<Level>();
        if (p == kFastUnheld || q == kFastUnheld)
            return kFastUnheld;
        if (p != q)
            return x.holdsNext() && y.holdsNext() ? (p < q ? -1 : 1) : int64_t(kFastUnheld);
        if (p == 0)
            return 0;
    }
}

// Compares the weights `a` and `b` from the end: the first that differ, or the fewer weights first.
int64_t compareBackward(const RawArray<uint32_t>& a, const RawArray<uint32_t>& b) {
    for (uint32_t k = 0; k < a.count && k < b.count; ++k) {
        uint32_t x = a.data[a.count - 1 - k];
        uint32_t y = b.data[b.count - 1 - k];
        if (x != y)
            return x < y ? -1 : 1;
    }
    return a.count == b.count ? 0 : a.count < b.count ? -1 : 1;
}

// Returns the comparison of two strings by the table at the levels of `strength` up to the tertiary, or kFastUnheld
// where they have a character that it does not hold. The table's characters weigh alone, so the comparison starts after
// the characters that the strings share, the bytes before `common`, which the table must hold.
int64_t fastCompare(Comparer& c, const FastLatin& fast, PrStringView a, PrStringView b, size_t common) {
    PrIntlCollationStrength strength = c.options.strength;
    PrStringView wholeA = a;
    PrStringView wholeB = b;
    while (common > 0 && ((common < a.size && (uint8_t(a.data[common]) & 0xc0) == 0x80) ||
            (common < b.size && (uint8_t(b.data[common]) & 0xc0) == 0x80)))
        --common;
    if (!fastHolds(fast, prStringSlice(a, 0, common)))
        return kFastUnheld;
    // A contracting character at the end of the shared characters weighs by the character after it.
    while (fast.slotTotal != 0 && common > 0) {
        size_t before = common - 1;
        while (before > 0 && (uint8_t(a.data[before]) & 0xc0) == 0x80)
            --before;
        size_t at = before;
        uint32_t last = fastCharacter(a, &at);
        if (last == kFastLatinEnd || fast.counts[last] != kFastLatinContracting)
            break;
        common = before;
    }
    a = prStringFrom(a, common);
    b = prStringFrom(b, common);
    int64_t result = fastLevel<&FastWeight::primary>(fast, a, b);
    // Past the primary level, the readers have read every character.
    if (result == 0 && c.options.caseLevel)
        result = fastLevel<&FastWeight::caseWeight>(fast, a, b);
    if (result == 0 && strength >= PrIntlCollationStrength_Secondary && c.backwards) {
        // A secondary level weighed from the end weighs the shared characters too, which its alignment reads.
        for (uint32_t side = 0; side < 2; ++side) {
            RawArray<uint32_t>& out = c.backward[side];
            out.count = 0;
            FastReader reader = {fast, side == 0 ? wholeA : wholeB, 0, 0, kFastLatinAbsent};
            for (uint32_t w; (w = reader.weight<&FastWeight::secondary>()) != 0;)
                out.push(w);
        }
        result = compareBackward(c.backward[0], c.backward[1]);
    } else if (result == 0 && strength >= PrIntlCollationStrength_Secondary) {
        result = fastLevel<&FastWeight::secondary>(fast, a, b);
    }
    if (result == 0 && strength >= PrIntlCollationStrength_Tertiary)
        result = fastLevel<&FastWeight::tertiary>(fast, a, b);
    return result;
}

// Makes the table of fast comparisons, or returns null where the options weigh a level past the tertiary, which it does
// not hold.
PR_NOINLINE FastLatin* PR_NULLABLE makeFast(Comparer& c) {
    const PrIntlCollatorOptions& o = c.options;
    if (o.strength > PrIntlCollationStrength_Tertiary)
        return nullptr;
    FastLatin* fast = allocZeroed<FastLatin>();
    // The NFD of each character, its first code point, and the code points of the table's characters that begin one.
    RawArray<uint32_t> decompositions[kFastLatinEnd] = {};
    Side side = {};
    for (uint32_t codePoint = 0; codePoint < kFastLatinEnd; ++codePoint) {
        char bytes[kPrUtf8MaxBytes];
        PrStringView text = {bytes, prWtf8Encode(codePoint, bytes)};
        startSide(&side, text, 0, 0);
        while (weighNext(c, &side)) {
        }
        decompositions[codePoint].append(side.text.data, side.text.count);
        bool held = side.weights.count <= kFastLatinWeights;
        // A digit that a numeric comparison reads as part of a number, and, where the alternate shifts variable
        // characters, one whose first element has no primary weight, which a variable character before it shifts too.
        held = held && !(o.numeric == PrCollationNumeric_On && digitValue(c, codePoint) >= 0);
        if (held && o.alternate == PrIntlCollationAlternate_Shifted && side.weights.count != 0) {
            const Weights& first = side.weights.data[0];
            held = !(first.primary == 0 && (first.quaternary == 0 || first.quaternary == 0xffffffff));
        }
        // A character that a prefix of the tailoring follows is weighed by the characters before it.
        for (uint32_t i = 0; held && c.tailoring != nullptr && i < side.text.count; ++i) {
            uint32_t tailored = Table{c.tailoring}.tailored(side.text.data[i]);
            held = (tailored & kIntlTailoredIndirect) == 0 || (tailored & kIntlTailoredKind) != kIntlTailoredPrefix;
        }
        fast->counts[codePoint] = held ? uint8_t(side.weights.count) : kFastLatinAbsent;
        for (uint32_t i = 0; held && i < side.weights.count; ++i) {
            const Weights& w = side.weights.data[i];
            fast->weights[codePoint][i] = fastWeightOf(w);
        }
    }
    for (uint32_t codePoint = 0; codePoint < kFastLatinEnd; ++codePoint) {
        const RawArray<uint32_t>& nfd = decompositions[codePoint];
        fast->firsts[codePoint] = uint16_t(nfd.count != 0 && nfd.data[0] < kFastLatinEnd ? nfd.data[0] : codePoint);
    }
    // A character that is its own NFD and whose contractions are each of it and one code point, one of them ASCII, as
    // Spanish's c is of ch, contracts: the table holds each contraction's weights, which the reader takes where the
    // character after it continues one. A character whose continuations are none of them ASCII, rare in text, is left
    // to the rule below instead, so that it reads alone.
    for (uint32_t codePoint = 0; codePoint < kFastLatinEnd; ++codePoint) {
        const RawArray<uint32_t>& nfd = decompositions[codePoint];
        if (fast->counts[codePoint] == kFastLatinAbsent || nfd.count != 1 || nfd.data[0] != codePoint)
            continue;
        Table table = {};
        const uint32_t* PR_NULLABLE block = table.contractions(valueOf(c, nfd, 0, &table));
        if (block == nullptr)
            continue;
        // Each contraction is of it and one code point, one of them ASCII. A continuation past kFastLatinEnd, as the
        // caron that Czech's c takes, needs no slot: the reader stops at it, as the table does not hold it.
        bool contracts = true;
        bool ascii = false;
        uint32_t held = 0;
        const uint32_t* entry = block + 2;
        for (uint32_t k = 0; contracts && k < block[1]; ++k) {
            contracts = entry[0] == 1;
            ascii = ascii || entry[1] < 0x80;
            held += entry[1] < kFastLatinEnd;
            entry += entry[0] + 2;
        }
        if (!contracts || !ascii || fast->slotTotal + 1 + held > kFastSlots)
            continue;
        // Its own weights in its first slot, and each contraction's in a slot after.
        uint32_t first = fast->slotTotal;
        fast->counts[kFastLatinEnd + first] = fast->counts[codePoint];
        for (uint32_t i = 0; i < kFastLatinWeights; ++i)
            fast->weights[kFastLatinEnd + first][i] = fast->weights[codePoint][i];
        entry = block + 2;
        uint32_t slot = first;
        for (uint32_t k = 0; contracts && k < block[1]; ++k, entry += entry[0] + 2) {
            if (entry[1] >= kFastLatinEnd)
                continue;
            char bytes[2 * kPrUtf8MaxBytes];
            uint32_t size = prWtf8Encode(codePoint, bytes);
            size += prWtf8Encode(entry[1], bytes + size);
            startSide(&side, PrStringView{bytes, size}, 0, 0);
            while (weighNext(c, &side)) {
            }
            contracts = side.weights.count <= kFastLatinWeights;
            ++slot;
            fast->continuations[slot] = uint16_t(entry[1]);
            fast->counts[kFastLatinEnd + slot] = uint8_t(side.weights.count);
            for (uint32_t i = 0; contracts && i < side.weights.count; ++i)
                fast->weights[kFastLatinEnd + slot][i] = fastWeightOf(side.weights.data[i]);
        }
        if (contracts) {
            fast->slotFirst[codePoint] = uint8_t(first);
            fast->slotCount[codePoint] = uint8_t(1 + held);
            fast->slotTotal += 1 + held;
            fast->counts[codePoint] = kFastLatinContracting;
        }
    }
    // Another character that begins a contraction, in its NFD, that the first code point of a held character continues
    // is weighed by the characters after it. Where the continuation is ASCII, the character that begins the contraction
    // is left out; and otherwise the characters that begin with the continuation are, as the middle dot of Catalan's
    // l·l is, so that the letters that most text holds stay. Leaving one out may leave out another's continuation,
    // until none changes.
    for (bool changed = true; changed;) {
        changed = false;
        bool starts[kFastLatinEnd] = {};
        for (uint32_t codePoint = 0; codePoint < kFastLatinEnd; ++codePoint) {
            if (fast->counts[codePoint] != kFastLatinAbsent && decompositions[codePoint].count != 0 &&
                    decompositions[codePoint].data[0] < kFastLatinEnd)
                starts[decompositions[codePoint].data[0]] = true;
        }
        for (uint32_t codePoint = 0; codePoint < kFastLatinEnd; ++codePoint) {
            if (fast->counts[codePoint] == kFastLatinAbsent || fast->counts[codePoint] == kFastLatinContracting)
                continue;
            const RawArray<uint32_t>& nfd = decompositions[codePoint];
            for (uint32_t i = 0; i < nfd.count && fast->counts[codePoint] != kFastLatinAbsent; ++i) {
                Table table = {};
                const uint32_t* PR_NULLABLE block = table.contractions(valueOf(c, nfd, i, &table));
                const uint32_t* entry = block != nullptr ? block + 2 : nullptr;
                // A contraction continues past the character where the rest of its NFD begins the contraction's
                // continuation, with the code point after that rest.
                uint32_t rest = nfd.count - 1 - i;
                for (uint32_t k = 0; block != nullptr && k < block[1]; ++k) {
                    uint32_t length = entry[0];
                    bool past = length > rest && prMemEquals(entry + 1, nfd.data + i + 1, rest * sizeof(uint32_t));
                    uint32_t continuation = past ? entry[1 + rest] : kFastLatinEnd;
                    if (continuation < kFastLatinEnd && starts[continuation]) {
                        if (continuation < 0x80) {
                            fast->counts[codePoint] = kFastLatinAbsent;
                        } else {
                            for (uint32_t other = 0; other < kFastLatinEnd; ++other) {
                                if (decompositions[other].count != 0 && decompositions[other].data[0] == continuation)
                                    fast->counts[other] = kFastLatinAbsent;
                            }
                        }
                        changed = true;
                        break;
                    }
                    entry += length + 2;
                }
            }
        }
    }
    fast->asciiHeld = true;
    for (uint32_t codePoint = 0; codePoint < 0x80; ++codePoint)
        fast->asciiHeld = fast->asciiHeld && fast->counts[codePoint] != kFastLatinAbsent;
    for (RawArray<uint32_t>& nfd : decompositions)
        nfd.reset();
    side.text.reset();
    side.weights.reset();
    return fast;
}

// Sets `*out` to the weights of a character that no context changes: those of its NFD alone, which begins with a
// starter. The character's context changes them where a prefix of the tailoring precedes one of its code points, where
// a contraction that one begins may continue past it, as one does where the rest of its NFD begins the contraction's
// continuation, where the options read a digit as part of a number, and, where the alternate shifts variable
// characters, where its first element has no primary weight, which a variable character before it would shift too. A
// character after it that holds weights begins with a starter, which no contraction but a contiguous one or reordering
// crosses. A character that is its own NFD and begins contractions is held as contracting, and weighs by the characters
// after it as it is read. The separator of parts is not held for a level weighed from the end, which it divides.
void computeHeld(Comparer& c, uint32_t codePoint, HeldEntry* out) {
    out->count = kHeldAbsent;
    if (codePoint - 0xd800 < 0x800 || (codePoint == kSeparator && c.backwards))
        return;
    char bytes[kPrUtf8MaxBytes];
    Side& side = c.held->side;
    startSide(&side, PrStringView{bytes, prUtf8Encode(codePoint, bytes)}, 0, 0);
    while (weighNext(c, &side)) {
    }
    const RawArray<uint32_t>& nfd = side.text;
    if (nfd.count == 0 || side.weights.count > kHeldWeights)
        return;
    bool alone = nfd.count == 1 && nfd.data[0] == codePoint;
    // A mark of its own weighs alone after a character that no contraction continues with it, and in canonical order,
    // which the reader checks. After a variable character that the alternate shifts, it is shifted too.
    uint8_t combining = prUnicodeCombiningClass(nfd.data[0]);
    if (combining != 0 && (!alone || c.options.alternate == PrIntlCollationAlternate_Shifted))
        return;
    bool markSafe = true;
    bool prefixed = false;
    bool contracting = false;
    for (uint32_t i = 0; i < nfd.count; ++i) {
        if (c.options.numeric == PrCollationNumeric_On && digitValue(c, nfd.data[i]) >= 0)
            return;
        if (c.tailoring != nullptr) {
            uint32_t tailored = Table{c.tailoring}.tailored(nfd.data[i]);
            if ((tailored & kIntlTailoredIndirect) != 0 && (tailored & kIntlTailoredKind) == kIntlTailoredPrefix) {
                // One that is its own NFD, after a prefix no longer than the context that a reader tracks, weighs by
                // the code points before it as it is read.
                if (!alone || c.tailoring->prefixLength > kHeldContext)
                    return;
                prefixed = true;
                continue;
            }
        }
        Table table = {};
        const uint32_t* PR_NULLABLE block = table.contractions(valueOf(c, nfd, i, &table));
        const uint32_t* entry = block != nullptr ? block + 2 : nullptr;
        if (block != nullptr && combining != 0)
            return;
        // A contraction that a mark continues may take a mark after the character discontiguously.
        for (uint32_t k = 0; block != nullptr && k < block[1]; ++k) {
            for (uint32_t j = 0; j < entry[0]; ++j)
                markSafe = markSafe && prUnicodeCombiningClass(entry[1 + j]) == 0;
            entry += entry[0] + 2;
        }
        entry = block != nullptr ? block + 2 : nullptr;
        if (block != nullptr && alone) {
            contracting = true;
            continue;
        }
        alone = alone && block == nullptr;
        uint32_t rest = nfd.count - 1 - i;
        for (uint32_t k = 0; block != nullptr && k < block[1]; ++k) {
            uint32_t length = entry[0];
            if (length > rest && prMemEquals(entry + 1, nfd.data + i + 1, rest * sizeof(uint32_t)))
                return;
            entry += length + 2;
        }
    }
    if (c.options.alternate == PrIntlCollationAlternate_Shifted && side.weights.count != 0) {
        const Weights& first = side.weights.data[0];
        if (first.primary == 0 && (first.quaternary == 0 || first.quaternary == 0xffffffff))
            return;
    }
    out->first = nfd.data[0];
    out->combining = combining != 0 ? combining : kHeldStarter;
    out->markFloor = markSafe ? prUnicodeCombiningClass(nfd.data[nfd.count - 1]) : kHeldStarter;
    out->tailCount = uint8_t(nfd.count < kHeldContext ? nfd.count : kHeldContext);
    for (uint32_t k = 0; k < out->tailCount; ++k)
        out->tail[k] = nfd.data[nfd.count - 1 - k];
    out->prefixed = prefixed;
    out->contracting = contracting && !prefixed;
    if (contracting && prefixed)
        return;
    out->count = uint8_t(side.weights.count);
    // A mark after another is changed by one after it of a lesser class, which NFD moves before it.
    out->alone = alone && combining == 0;
    for (uint32_t i = 0; i < side.weights.count; ++i) {
        const Weights& w = side.weights.data[i];
        out->weights[i] = fastWeightOf(w);
    }
}

// Writes the weights of `codePoint`, a prefixed character that the cache holds, after the code points `context`, the
// nearest first, to `out`, and returns how many there are, or kHeldAbsent where its value there is one that the cache
// does not weigh: of a contraction, of more than kHeldWeights elements, or of a first element that a shifted variable
// character before it would shift.
uint32_t computePrefixed(Comparer& c, uint32_t codePoint, const uint32_t* context, uint32_t contextCount,
        FastWeight out[kHeldWeights]) {
    uint32_t tailored = Table{c.tailoring}.tailored(codePoint);
    const uint32_t* block = c.tailoring->pool + (tailored & kIntlTailoredOffsetMask);
    uint32_t value = block[0];
    const uint32_t* entry = block + 2;
    for (uint32_t i = 0; i < block[1]; ++i) {
        uint32_t length = entry[0];
        bool matches = length <= contextCount;
        for (uint32_t k = 0; matches && k < length; ++k)
            matches = context[k] == entry[1 + k];
        if (matches) {
            value = entry[1 + length];
            break;
        }
        entry += length + 2;
    }
    Table table = {.tailoring = c.tailoring};
    if (table.contractions(value) != nullptr)
        return kHeldAbsent;
    c.single.count = 0;
    table.append(codePoint, value, &c.single);
    Side& side = c.held->side;
    side.weights.count = 0;
    side.afterVariable = false;
    for (const Element& e : c.single.span())
        pushWeights(c, &side, e);
    if (side.weights.count > kHeldWeights)
        return kHeldAbsent;
    if (c.options.alternate == PrIntlCollationAlternate_Shifted && side.weights.count != 0) {
        const Weights& first = side.weights.data[0];
        if (first.primary == 0 && (first.quaternary == 0 || first.quaternary == 0xffffffff))
            return kHeldAbsent;
    }
    for (uint32_t i = 0; i < side.weights.count; ++i) {
        const Weights& w = side.weights.data[i];
        out[i] = fastWeightOf(w);
    }
    return side.weights.count;
}

// Returns computePrefixed's weights of a prefixed character after the code points `context`, from the cache.
const PrefixedEntry& heldPrefixed(Comparer& c, uint32_t codePoint, const uint32_t* context, uint32_t contextCount) {
    uint32_t c0 = contextCount > 0 ? context[0] : 0;
    uint32_t c1 = contextCount > 1 ? context[1] : 0;
    uint32_t hash = (codePoint * 31 + c0) * 31 + c1 + contextCount;
    PrefixedEntry& entry = c.held->prefixed[(hash ^ hash >> 11) % kPrefixedSlots];
    bool same = entry.codePoint == codePoint + 1 && entry.contextCount == contextCount &&
        (contextCount < 1 || entry.context[0] == c0) && (contextCount < 2 || entry.context[1] == c1);
    if (!same) {
        entry.codePoint = codePoint + 1;
        entry.contextCount = contextCount;
        entry.context[0] = c0;
        entry.context[1] = c1;
        entry.count = computePrefixed(c, codePoint, context, contextCount, entry.weights);
    }
    return entry;
}

// Writes the weights of `codePoint`, a contracting character that the cache holds, continued by the `length` code
// points `continuation` (none for the character alone), to `out`, and returns how many there are, or kHeldAbsent as
// computePrefixed does.
uint32_t computeContracted(Comparer& c, uint32_t codePoint, const uint32_t* continuation, uint32_t length,
        FastWeight out[kHeldWeights]) {
    RawArray<uint32_t>& text = c.rest;
    text.count = 0;
    text.push(codePoint);
    Table table = {};
    uint32_t value = valueOf(c, text, 0, &table);
    const uint32_t* block = table.contractions(value);
    PR_ASSERT(block != nullptr);
    value = block[0];
    const uint32_t* entry = block + 2;
    for (uint32_t k = 0; length != 0 && k < block[1]; ++k) {
        if (entry[0] == length && prMemEquals(entry + 1, continuation, length * sizeof(uint32_t))) {
            value = entry[1 + length];
            break;
        }
        entry += entry[0] + 2;
    }
    c.single.count = 0;
    table.append(codePoint, value, &c.single);
    Side& side = c.held->side;
    side.weights.count = 0;
    side.afterVariable = false;
    for (const Element& e : c.single.span())
        pushWeights(c, &side, e);
    if (side.weights.count > kHeldWeights)
        return kHeldAbsent;
    if (c.options.alternate == PrIntlCollationAlternate_Shifted && side.weights.count != 0) {
        const Weights& first = side.weights.data[0];
        if (first.primary == 0 && (first.quaternary == 0 || first.quaternary == 0xffffffff))
            return kHeldAbsent;
    }
    for (uint32_t i = 0; i < side.weights.count; ++i)
        out[i] = fastWeightOf(side.weights.data[i]);
    return side.weights.count;
}

// Returns computeContracted's weights of a contracting character with its continuation, from the cache.
const ContractedEntry& heldContracted(Comparer& c, uint32_t codePoint, const uint32_t* continuation, uint32_t length) {
    uint32_t hash = codePoint;
    for (uint32_t k = 0; k < length; ++k)
        hash = hash * 31 + continuation[k];
    hash += length;
    ContractedEntry& entry = c.held->contracted[(hash ^ hash >> 11) % kContractedSlots];
    bool same = entry.codePoint == codePoint + 1 && entry.length == length &&
        prMemEquals(entry.continuation, continuation, length * sizeof(uint32_t));
    if (!same) {
        entry.codePoint = codePoint + 1;
        entry.length = length;
        prMemCopy(entry.continuation, continuation, length * sizeof(uint32_t));
        entry.count = computeContracted(c, codePoint, continuation, length, entry.weights);
    }
    return entry;
}

// Returns the cached weights of a character, or null if its context may change them (computeHeld).
PR_FORCE_INLINE const HeldEntry* PR_NULLABLE heldEntry(Comparer& c, uint32_t codePoint) {
    HeldEntry& entry = c.held->entries[(codePoint ^ codePoint >> 9) % kHeldSlots];
    if (entry.key != codePoint + 1) {
        entry.key = codePoint + 1;
        computeHeld(c, codePoint, &entry);
    }
    return entry.count != kHeldAbsent ? &entry : nullptr;
}

// Returns the code point at byte `*at` of `text`, which it passes: of one, two or three bytes of well-formed UTF-8
// inline, as most text is, and of any other by prWtf8Decode, which reads WTF-8's surrogates.
PR_FORCE_INLINE uint32_t decodeAt(PrStringView text, size_t* at) {
    const uint8_t* bytes = PR_POINTER_CAST(const uint8_t*, text.data) + *at;
    size_t left = text.size - *at;
    uint32_t lead = bytes[0];
    if (lead < 0x80) {
        *at += 1;
        return lead;
    }
    if (lead >= 0xc2 && lead < 0xe0 && left >= 2 && (bytes[1] & 0xc0) == 0x80) {
        *at += 2;
        return (lead & 0x1f) << 6 | (uint32_t(bytes[1]) & 0x3f);
    }
    if (lead >= 0xe1 && lead < 0xf0 && lead != 0xed && left >= 3 && (bytes[1] & 0xc0) == 0x80 && (bytes[2] & 0xc0) == 0x80) {
        *at += 3;
        return (lead & 0x0f) << 12 | (uint32_t(bytes[1]) & 0x3f) << 6 | (uint32_t(bytes[2]) & 0x3f);
    }
    uint32_t codePoint = 0;
    *at += prWtf8Decode(text, *at, &codePoint);
    return codePoint;
}

// Reads the weights of one level of a string by the cache. The weights of the character being read are copied, since
// the other string's next character may take its slot.
struct HeldReader {
    PrStringView text;
    size_t at;
    uint32_t weights[kHeldWeights];
    uint32_t count;
    uint32_t next;
    bool alone;            // whether the character being read is one that no character after it changes
    bool prefixes;         // whether the tailoring has prefixes, which read the context
    uint8_t markFloor = 0; // the least combining class of a mark after the characters read that weighs alone

    // A run of ASCII digits that a numeric comparison weighs as its number (weighNext): the next of its elements, and
    // the bytes of its digits past its leading zeros, which are none if it is all zeros.
    bool run;
    uint32_t runStep;
    size_t runFirst;
    size_t runEnd;

    // The code points before the character after the one being read, the nearest first.
    uint32_t context[kHeldContext];
    uint32_t contextCount;

    // Returns the next weight of the level that is not zero, zero at the end, or kFastUnheld at a character whose
    // context may change its weights.
    template <uint32_t FastWeight::*Level>
    uint32_t weight(Comparer& c) {
        for (;;) {
            while (next < count) {
                uint32_t value = weights[next++];
                if (value != 0)
                    return value;
            }
            if (run) {
                uint32_t value = runWeight<Level>(c);
                if (value != 0)
                    return value;
                continue;
            }
            if (at == text.size)
                return 0;
            uint32_t codePoint = decodeAt(text, &at);
            if (codePoint - '0' < 10 && c.options.numeric == PrCollationNumeric_On) {
                if (!startRun(c))
                    return kFastUnheld;
                continue;
            }
            const HeldEntry* PR_NULLABLE entry = heldEntry(c, codePoint);
            if (entry == nullptr)
                return kFastUnheld;
            // A mark after one of a greater class, which NFD reorders, or after a character that a contraction may take
            // it into, weighs by the elements.
            if (entry->combining < markFloor)
                return kFastUnheld;
            markFloor = entry->markFloor;
            alone = entry->alone;
            if (entry->contracting) {
                uint32_t last = 0;
                const ContractedEntry* PR_NULLABLE contracted = contract(c, codePoint, &last);
                if (contracted == nullptr || contracted->count == kHeldAbsent)
                    return kFastUnheld;
                markFloor = 0;
                count = contracted->count;
                for (uint32_t i = 0; i < count; ++i)
                    weights[i] = contracted->weights[i].*Level;
                // The entry's slot may hold another character now; the contraction's last code point is the context.
                next = 0;
                if (prefixes)
                    push(last);
                continue;
            }
            if (entry->prefixed) {
                const PrefixedEntry& prefixed = heldPrefixed(c, codePoint, context, contextCount);
                if (prefixed.count == kHeldAbsent)
                    return kFastUnheld;
                count = prefixed.count;
                for (uint32_t i = 0; i < count; ++i)
                    weights[i] = prefixed.weights[i].*Level;
            } else {
                count = entry->count;
                for (uint32_t i = 0; i < count; ++i)
                    weights[i] = entry->weights[i].*Level;
            }
            // The character's NFD ends the context of the one after it, where the tailoring has prefixes.
            if (!prefixes) {
                next = 0;
                continue;
            }
            uint32_t tail = entry->tailCount;
            uint32_t kept = contextCount < kHeldContext - tail ? contextCount : kHeldContext - tail;
            for (uint32_t k = kept; k-- > 0;)
                context[tail + k] = context[k];
            for (uint32_t k = 0; k < tail; ++k)
                context[k] = entry->tail[k];
            contextCount = tail + kept;
            next = 0;
        }
    }

    // Returns the weights of `codePoint`, a contracting character that the reader has just read, with its longest
    // contraction's continuation in the code points after it, which it passes, or null where the elements decide: where
    // the code points that a contraction may continue it with are not their own NFD or not in canonical order, or where
    // a non-starter follows the match, which a contraction may take discontiguously (UTS #10, S2.1) or which reorders
    // with it. Sets `last` to the last code point that it weighs.
    const ContractedEntry* PR_NULLABLE contract(Comparer& c, uint32_t codePoint, uint32_t* last) {
        // The code points after it, up to the longest continuation that the cache holds, as far as each is its own NFD,
        // and the non-starters among them in canonical order.
        uint32_t following[kContractedLength];
        size_t ends[kContractedLength];
        uint32_t peeked = 0;
        bool stopped = false;
        uint8_t lastClass = 0;
        // A character that NFD changes ends them: its NFD's first code point continues no contraction past it there, or
        // the elements decide.
        uint32_t decomposedFirst = UINT32_MAX;
        for (size_t after = at; peeked < kContractedLength && after < text.size; ++peeked) {
            uint32_t peek = decodeAt(text, &after);
            // ASCII is its own NFD, of starters.
            uint8_t combining = peek < 0x80 ? 0 : prUnicodeCombiningClass(peek);
            bool decomposes = peek >= 0x80 && (prUnicodeFlags(peek) & PrUnicodeFlag_CanonicalDecomposition) != 0;
            if (combining != 0 && combining < lastClass) {
                stopped = true;
                break;
            }
            if (decomposes) {
                const HeldEntry* PR_NULLABLE held = heldEntry(c, peek);
                if (held == nullptr) {
                    stopped = true;
                    break;
                }
                decomposedFirst = held->first;
                break;
            }
            lastClass = combining;
            following[peeked] = peek;
            ends[peeked] = after;
        }
        bool limited = stopped || (peeked == kContractedLength && ends[peeked - 1] < text.size);
        // The longest contraction that the code points after it continue, which its block lists first. One longer than
        // those read decides nothing where the text goes on past them.
        Table table = {};
        RawArray<uint32_t>& one = c.rest;
        one.count = 0;
        one.push(codePoint);
        const uint32_t* block = table.contractions(valueOf(c, one, 0, &table));
        PR_ASSERT(block != nullptr);
        uint32_t matched = 0;
        const uint32_t* entry = block + 2;
        for (uint32_t k = 0; k < block[1]; ++k) {
            uint32_t length = entry[0];
            if (length > peeked) {
                bool prefix = prMemEquals(entry + 1, following, peeked * sizeof(uint32_t));
                if (prefix && (limited || entry[1 + peeked] == decomposedFirst))
                    return nullptr;
            } else if (prMemEquals(entry + 1, following, length * sizeof(uint32_t))) {
                matched = length;
                break;
            }
            entry += length + 2;
        }
        // The code point after the match begins a character's NFD with a starter, or the text ends.
        size_t after = matched == 0 ? at : ends[matched - 1];
        if (after < text.size) {
            size_t end = after;
            uint32_t following0 = decodeAt(text, &end);
            if (following0 >= 0x80 && (prUnicodeFlags(following0) & PrUnicodeFlag_CanonicalDecomposition) != 0) {
                PrUnicodeNfdReader reader;
                prUnicodeNfdReaderStart(&reader, prStringSlice(text, after, end - after));
                prUnicodeNfdReaderNext(&reader, &following0);
            }
            if (following0 >= 0x80 && prUnicodeCombiningClass(following0) != 0)
                return nullptr;
        }
        at = after;
        alone = true;
        *last = matched == 0 ? codePoint : following[matched - 1];
        return &heldContracted(c, codePoint, following, matched);
    }

    // Starts the run of digits whose first is the byte before `at`, and passes it. Returns false where a digit that is
    // not ASCII continues it, which the run's number reads.
    bool startRun(Comparer& c) {
        size_t begin = at - 1;
        size_t end = at;
        while (end < text.size && uint8_t(text.data[end] - '0') < 10)
            ++end;
        if (end < text.size && uint8_t(text.data[end]) >= 0x80) {
            size_t after = end;
            if (digitValue(c, decodeAt(text, &after)) >= 0)
                return false;
        }
        size_t first = begin;
        while (first < end && text.data[first] == '0')
            ++first;
        run = true;
        runStep = 0;
        markFloor = 0;
        runFirst = first;
        runEnd = end;
        at = end;
        alone = true;
        count = 0;
        next = 0;
        if (prefixes)
            push(uint8_t(text.data[end - 1]));
        return true;
    }

    // Makes `codePoint` the nearest of the context.
    void push(uint32_t codePoint) {
        for (uint32_t k = kHeldContext - 1; k > 0; --k)
            context[k] = context[k - 1];
        context[0] = codePoint;
        contextCount = contextCount < kHeldContext ? contextCount + 1 : kHeldContext;
    }

    // Returns the weight of the level of the run's next element, and passes it: the digit zero's, the number of its
    // digits past its leading zeros, or 1 if they are all zeros and then 1 again, and each digit's value plus one.
    template <uint32_t FastWeight::*Level>
    uint32_t runWeight(Comparer& c) {
        const FastWeight& zero = c.held->digitZero;
        bool zeros = runFirst == runEnd;
        uint32_t step = runStep++;
        uint32_t elements = zeros ? 3 : 2 + uint32_t(runEnd - runFirst);
        if (runStep >= elements)
            run = false;
        if (step == 0 || Level != &FastWeight::primary)
            return zero.*Level;
        uint32_t value = 0;
        if (step == 1)
            value = zeros ? 1 : uint32_t(runEnd - runFirst);
        else if (zeros)
            value = 1;
        else
            value = uint32_t(text.data[runFirst + step - 2] - '0') + 1;
        return reordered(c.tailoring, value);
    }

    // Returns whether the weights read are the string's: whether the character being read is one that no character
    // after it changes, the string ends, or the character after it is a mark that weighs alone there or another that
    // begins a run of digits or holds its weights.
    bool holdsNext(Comparer& c) const {
        if (alone || at == text.size)
            return true;
        size_t after = at;
        uint32_t following = decodeAt(text, &after);
        if (following - '0' < 10 && c.options.numeric == PrCollationNumeric_On)
            return true;
        const HeldEntry* PR_NULLABLE entry = heldEntry(c, following);
        return entry != nullptr && entry->combining >= markFloor;
    }
};

// Returns the comparison of a level of two strings by the cache, or kFastUnheld if it reaches a character whose context
// may change its weights, or decides before one, which may change the weights before it.
template <uint32_t FastWeight::*Level>
int64_t heldLevel(Comparer& c, PrStringView a, PrStringView b, const uint32_t* context, uint32_t contextCount) {
    bool prefixes = c.tailoring != nullptr && c.tailoring->prefixLength != 0;
    HeldReader x = {.text = a, .prefixes = prefixes, .contextCount = contextCount};
    HeldReader y = {.text = b, .prefixes = prefixes, .contextCount = contextCount};
    for (uint32_t k = 0; k < contextCount; ++k)
        x.context[k] = y.context[k] = context[k];
    for (;;) {
        uint32_t p = x.weight<Level>(c);
        uint32_t q = y.weight<Level>(c);
        if (p == kFastUnheld || q == kFastUnheld)
            return kFastUnheld;
        if (p != q)
            return x.holdsNext(c) && y.holdsNext(c) ? (p < q ? -1 : 1) : int64_t(kFastUnheld);
        if (p == 0)
            return 0;
    }
}

// Returns the comparison of two strings by the cache of the characters that no context changes, as fastCompare compares
// by its table, or kFastUnheld where they have a character that it does not hold. The levels past the tertiary compare
// otherwise where those decide.
int64_t heldCompare(Comparer& c, PrStringView a, PrStringView b, size_t start) {
    const PrIntlCollatorOptions& o = c.options;
    if (c.held == nullptr) {
        c.held = allocZeroed<HeldCache>();
        if (o.numeric == PrCollationNumeric_On) {
            Side& side = c.held->side;
            side.weights.count = 0;
            side.afterVariable = false;
            pushWeights(c, &side, {.primary = c.digits[0], .secondary = kCommonSecondary, .tertiary = kCommonTertiary});
            const Weights& w = side.weights.data[0];
            c.held->digitZero = fastWeightOf(w);
        }
    }
    // The code points before the start, which are ASCII (startOf), are the context of a prefixed character there.
    uint32_t context[kHeldContext];
    uint32_t contextCount = start < kHeldContext ? uint32_t(start) : kHeldContext;
    for (uint32_t k = 0; k < contextCount; ++k)
        context[k] = uint8_t(a.data[start - 1 - k]);
    a = prStringFrom(a, start);
    b = prStringFrom(b, start);
    int64_t result = heldLevel<&FastWeight::primary>(c, a, b, context, contextCount);
    // Past the primary level, the readers have read every character.
    if (result == 0 && o.caseLevel)
        result = heldLevel<&FastWeight::caseWeight>(c, a, b, context, contextCount);
    if (result == 0 && o.strength >= PrIntlCollationStrength_Secondary && c.backwards) {
        // A secondary level weighed from the end starts at the strings' start (startOf).
        PR_ASSERT(start == 0);
        for (uint32_t side = 0; side < 2; ++side) {
            RawArray<uint32_t>& out = c.backward[side];
            out.count = 0;
            bool prefixes = c.tailoring != nullptr && c.tailoring->prefixLength != 0;
            HeldReader reader = {.text = side == 0 ? a : b, .prefixes = prefixes};
            for (uint32_t w; (w = reader.weight<&FastWeight::secondary>(c)) != 0;) {
                PR_ASSERT(w != kFastUnheld);
                out.push(w);
            }
        }
        result = compareBackward(c.backward[0], c.backward[1]);
    } else if (result == 0 && o.strength >= PrIntlCollationStrength_Secondary) {
        result = heldLevel<&FastWeight::secondary>(c, a, b, context, contextCount);
    }
    if (result == 0 && o.strength >= PrIntlCollationStrength_Tertiary)
        result = heldLevel<&FastWeight::tertiary>(c, a, b, context, contextCount);
    if (result == 0 && o.strength >= PrIntlCollationStrength_Quaternary)
        return kFastUnheld;
    return result;
}

int compareElements(Comparer& c, PrStringView a, PrStringView b, size_t start, uint32_t context);

int compare(Comparer& c, PrStringView a, PrStringView b) {
    if (!c.fastMade) {
        c.fast = makeFast(c);
        c.fastMade = true;
    }
    size_t common = a.size == 0 || b.size == 0 ? 0 : prMemMismatch(a.data, b.data, a.size < b.size ? a.size : b.size);
    // The table's characters are below kFastLatinEnd, whose UTF-8 leads are below 0xc6, so where the strings differ in
    // a character of another lead, the table cannot compare them. Where they differ past a character's lead, they do so
    // in a character of the same lead, which either string's bytes find.
    PrStringView either = common < a.size ? a : b;
    size_t lead = common;
    while (lead > 0 && lead < either.size && (uint8_t(either.data[lead]) & 0xc0) == 0x80)
        --lead;
    bool beyond = false;
    if (lead < common)
        beyond = uint8_t(either.data[lead]) >= 0xc6;
    else
        beyond = (common < a.size && uint8_t(a.data[common]) >= 0xc6) || (common < b.size && uint8_t(b.data[common]) >= 0xc6);
    if (c.fast != nullptr && !beyond) {
        int64_t result = fastCompare(c, *c.fast, a, b, common);
        if (result != kFastUnheld)
            return int(result);
    }
    uint32_t context = c.tailoring != nullptr && c.tailoring->prefixLength > 1 ? c.tailoring->prefixLength : 1;
    // The characters after the start weigh as the whole strings weigh them, and one that a prefix of the tailoring
    // follows weighs by the characters before it, which makes it no character that weighs alike wherever it is. A start
    // is found only after an ASCII character, so where the shared characters end in another, the comparison of such
    // characters reads them from the strings' start rather than look for one.
    bool ascii = common > 0 && uint8_t(a.data[common - 1]) < 0x80;
    size_t start = ascii ? startOf(c, a, b, common, context) : 0;
    int64_t held = heldCompare(c, a, b, start);
    if (held != kFastUnheld)
        return int(held);
    if (!ascii && common > 0)
        start = startOf(c, a, b, common, context);
    return compareElements(c, a, b, start, start == 0 ? 0 : context);
}

// Compares `a` and `b` by the elements of each string's characters, from `start`, after the `context` code points
// before it.
int compareElements(Comparer& c, PrStringView a, PrStringView b, size_t start, uint32_t context) {
    const PrIntlCollatorOptions& o = c.options;
    Side* x = &c.sides[0];
    Side* y = &c.sides[1];
    startSide(x, a, start, context);
    startSide(y, b, start, context);
    for (;;) {
        uint32_t p = nextPrimary(c, x);
        uint32_t q = nextPrimary(c, y);
        if (p != q)
            return p < q ? -1 : 1;
        if (p == 0)
            break;
    }
    int result = 0;
    if (o.caseLevel) {
        // The case of each element with a primary weight, its lowercase first unless the case first is upper.
        result = compareLevel(x->weights, y->weights, false,
            [](const Weights& w) { return w.primary != 0 ? w.caseBits + 1 : 0; });
    }
    if (result == 0 && o.strength >= PrIntlCollationStrength_Secondary)
        result = compareLevel(x->weights, y->weights, c.backwards, [](const Weights& w) { return w.secondary; });
    if (result == 0 && o.strength >= PrIntlCollationStrength_Tertiary)
        result = compareLevel(x->weights, y->weights, false, [](const Weights& w) { return w.tertiary; });
    if (result == 0 && o.strength >= PrIntlCollationStrength_Quaternary &&
            o.alternate == PrIntlCollationAlternate_Shifted)
        result = compareLevel(x->weights, y->weights, false, [](const Weights& w) { return w.quaternary; });
    if (result == 0 && o.strength >= PrIntlCollationStrength_Identical)
        result = compareIdentical(prStringFrom(a, start), prStringFrom(b, start));
    return result;
}

// Returns the elements of an ASCII character alone, after no prefix and in no contraction, in the comparer's buffer.
const RawArray<Element>& elementsAlone(Comparer& c, uint32_t ch) {
    c.rest.count = 0;
    c.rest.push(ch);
    Table table = {};
    uint32_t value = valueOf(c, c.rest, 0, &table);
    if (const uint32_t* contractions = table.contractions(value))
        value = contractions[0];
    c.single.count = 0;
    table.append(ch, value, &c.single);
    return c.single;
}

// Returns the tailoring of a locale's collation: its standard one for None, its search one for Search, and otherwise
// the one of the collation's type if the locale has it, or else its standard one.
const IntlTailoring* PR_NULLABLE tailoringOf(PrIntlLocale locale, PrCollation collation) {
    const IntlLocaleCollations& collations = kIntlLocaleCollations[intlDataLocale(locale)];
    uint16_t index = collations.standard;
    if (collation == PrCollation_Search) {
        index = collations.search;
    } else {
        for (uint32_t i = 0; i < collations.count; ++i) {
            const IntlLocaleCollation& entry = kIntlCollationList[collations.offset + i];
            if (entry.collation == collation)
                index = entry.tailoring;
        }
    }
    return index == kIntlTailoringRoot ? nullptr : kIntlTailorings[index];
}

} // namespace

// A collator: its locale, and what it compares with.
struct IntlCollator {
    PrIntlLocale locale;
    Comparer collation;
};

int intlCollatorCompareElements(IntlCollator* collator, PrStringView a, PrStringView b) {
    Comparer& c = collator->collation;
    size_t common = a.size == 0 || b.size == 0 ? 0 : prMemMismatch(a.data, b.data, a.size < b.size ? a.size : b.size);
    uint32_t context = c.tailoring != nullptr && c.tailoring->prefixLength > 1 ? c.tailoring->prefixLength : 1;
    size_t start = common > 0 ? startOf(c, a, b, common, context) : 0;
    return compareElements(c, a, b, start, start == 0 ? 0 : context);
}

} // namespace pr_impl

using namespace pr_impl;

// A collator: its locale, and what it compares with.
struct PrIntlCollator : IntlCollator {};

PrIntlCollatorOptions prIntlCollatorOptionsDefault(void) {
    return {.strength = PrIntlCollationStrength_Tertiary};
}

PrIntlCollator* prIntlCollatorCreate(PrIntlLocale locale, const PrIntlCollatorOptions* options) {
    PrIntlCollator* collator = allocZeroed<PrIntlCollator>();
    collator->locale = locale;
    Comparer& c = collator->collation;
    c.options = *options;
    const IntlTailoring* PR_NULLABLE tailoring = tailoringOf(locale, options->collation);
    c.tailoring = tailoring;
    PrIntlCollatorOptions& o = c.options;
    // The settings that the options leave to the collation are its rules', or else the root collation's.
    if (o.alternate == PrIntlCollationAlternate_Default && tailoring != nullptr)
        o.alternate = tailoring->alternate;
    if (o.alternate == PrIntlCollationAlternate_Default)
        o.alternate = PrIntlCollationAlternate_NonIgnorable;
    if (o.caseFirst == PrCaseFirst_None && tailoring != nullptr)
        o.caseFirst = tailoring->caseFirst;
    if (o.caseFirst == PrCaseFirst_None)
        o.caseFirst = PrCaseFirst_Off;
    if (tailoring != nullptr) {
        o.caseLevel = o.caseLevel || tailoring->caseLevel;
        if (o.numeric == PrCollationNumeric_None && tailoring->numeric)
            o.numeric = PrCollationNumeric_On;
        c.backwards = tailoring->backwards;
    }
    if (o.numeric == PrCollationNumeric_None)
        o.numeric = PrCollationNumeric_Off;
    // The ASCII code points after which a comparison may not start, and the digits' primary weights, which a numeric
    // comparison reads.
    for (uint32_t w = 0; w < 2; ++w)
        c.unsafe[w] = kIntlCollationUnsafe[w] | (tailoring != nullptr ? tailoring->unsafe[w] : 0);
    if (o.numeric == PrCollationNumeric_On) {
        for (uint32_t d = 0; d < 10; ++d) {
            const RawArray<Element>& elements = elementsAlone(c, '0' + d);
            c.digits[d] = elements.count != 0 ? elements.data[0].primary : 0;
        }
        c.unsafe[0] |= uint64_t(0x3ff) << '0';
    }
    if (o.alternate == PrIntlCollationAlternate_Shifted) {
        for (uint32_t ch = 0; ch < 0x80; ++ch) {
            bool variable = false;
            for (const Element& e : elementsAlone(c, ch).span())
                variable =
                    variable || (e.primary >= kIntlCollationFirstVariable && e.primary <= kIntlCollationLastVariable);
            if (variable)
                c.unsafe[ch >> 6] |= uint64_t(1) << (ch & 63);
        }
    }
    return collator;
}

void prIntlCollatorDestroy(PrIntlCollator* PR_NULLABLE collator) {
    if (collator == nullptr)
        return;
    Comparer& c = collator->collation;
    for (Side& side : c.sides) {
        side.text.reset();
        side.weights.reset();
    }
    c.rest.reset();
    c.elements.reset();
    c.single.reset();
    for (RawArray<uint32_t>& weights : c.backward)
        weights.reset();
    prMemoryFree(c.fast);
    if (c.held != nullptr) {
        c.held->side.text.reset();
        c.held->side.weights.reset();
    }
    prMemoryFree(c.held);
    prMemoryFree(collator);
}

PrIntlLocale prIntlCollatorLocale(const PrIntlCollator* collator) {
    return collator->locale;
}

const PrIntlCollatorOptions* prIntlCollatorOptions(const PrIntlCollator* collator) {
    return &collator->collation.options;
}

int prIntlCollatorCompare(PrIntlCollator* collator, PrStringView a, PrStringView b) {
    if (a == b)
        return 0;
    return compare(collator->collation, a, b);
}
