// The order of the syllables of the nine Indic scripts that have an engine of their own
// (https://learn.microsoft.com/typography/script-development/devanagari, and the page of each other script).
//
// A syllable is put in order twice. First its characters go to the places of their classes around the base, which is
// the consonant that keeps its full form. Then, once the lookups have made the forms of the consonants, the glyphs that
// depend on those forms move: the vowel signs before the base, the repha, and a ra that is drawn before the base.

#include "text/backends/builtin/src/ot_indic.h"

#include "pr/sort.h"
#include "pr/unicode.h"

#include "text/backends/builtin/src/ot_lookup.h"
#include "text/backends/builtin/src/ot_syllable.h"

namespace pr_impl {

namespace {

// What makes a repha.
enum {
    RephaMode_Implicit,         // a ra and a halant that start a syllable
    RephaMode_Explicit,         // those and a joiner
    RephaMode_Character,        // a character
};
typedef uint8_t RephaMode;

// What differs between the scripts.
struct IndicScript {
    PrScript script;
    uint32_t halant;
    OtPlace rephaPlace;
    RephaMode rephaMode;
    bool hasBelowBeforeBase;    // the forms below the base apply to the consonants before it too
};

constexpr IndicScript kScripts[] = {
    {PrScript_Deva, 0x094d, OtPlace_BeforePost, RephaMode_Implicit, true},
    {PrScript_Beng, 0x09cd, OtPlace_AfterSub, RephaMode_Implicit, true},
    {PrScript_Guru, 0x0a4d, OtPlace_BeforeSub, RephaMode_Implicit, true},
    {PrScript_Gujr, 0x0acd, OtPlace_BeforePost, RephaMode_Implicit, true},
    {PrScript_Orya, 0x0b4d, OtPlace_AfterMain, RephaMode_Implicit, true},
    {PrScript_Taml, 0x0bcd, OtPlace_AfterPost, RephaMode_Implicit, true},
    {PrScript_Telu, 0x0c4d, OtPlace_AfterPost, RephaMode_Explicit, false},
    {PrScript_Knda, 0x0ccd, OtPlace_AfterPost, RephaMode_Implicit, false},
    {PrScript_Mlym, 0x0d4d, OtPlace_AfterMain, RephaMode_Character, true},
};

const IndicScript& scriptOf(PrScript script) {
    for (const IndicScript& candidate : kScripts) {
        if (candidate.script == script)
            return candidate;
    }
    return kScripts[0];
}

constexpr uint64_t kHalant = otClassBit(OtAksara_H);
constexpr uint64_t kJoiner = otClassBit(OtAksara_ZWJ);
constexpr uint64_t kJoiners = kJoiner | otClassBit(OtAksara_ZWNJ);
constexpr uint64_t kSigns = otClassBit(OtAksara_M) | otClassBit(OtAksara_MPst);
constexpr uint64_t kConsonants = otClassBit(OtAksara_C) | otClassBit(OtAksara_CS) | otClassBit(OtAksara_Ra) |
    otClassBit(OtAksara_CM) | otClassBit(OtAksara_V) | otClassBit(OtAksara_Placeholder) |
    otClassBit(OtAksara_DottedCircle);

// The classes of the glyphs that go wherever the one before them does.
constexpr uint64_t kAttached =
    kJoiners | kHalant | otClassBit(OtAksara_N) | otClassBit(OtAksara_RS) | otClassBit(OtAksara_CM);

// Returns true if the feature of the part would apply to `glyphs`. The first specification of the scripts lets a rule
// look around them, and the second does not, but for Malayalam.
bool wouldApply(const OtShape* shape, OtPart part, const uint16_t* glyphs, uint32_t count) {
    const OtPlan* plan = shape->plan;
    bool isBare = !plan->isOldIndic && plan->key.script != PrScript_Mlym;
    const OtPlanPart& range = plan->parts[part];
    for (uint32_t i = 0; i < range.lookupCount; ++i) {
        const OtPlanLookup& lookup = plan->lookups[OtLayout_Substitution].data[range.firstLookup + i];
        if (otLookupWouldApply(lookup.lookup, glyphs, count, isBare))
            return true;
    }
    return false;
}

// Returns the place of a consonant by the forms that the font has of it after a halant. Some fonts of the second
// specification have their lookups in the order of the first, with the halant last, so either is read.
OtPlace placeOf(const OtShape* shape, uint16_t consonant, uint16_t halant) {
    const uint16_t glyphs[] = {halant, consonant, halant};
    auto hasForm = [&](OtPart part) {
        return wouldApply(shape, part, glyphs, 2) || wouldApply(shape, part, glyphs + 1, 2);
    };
    if (hasForm(OtPart_Below) || hasForm(OtPart_Vattu))
        return OtPlace_Below;
    if (hasForm(OtPart_Post) || hasForm(OtPart_Prebase))
        return OtPlace_Post;
    return OtPlace_Base;
}

// The syllable [start, end) being reordered, and its base, or `end` if it has none.
struct Syllable {
    OtShape* shape;
    const IndicScript* script;
    OtGlyph* data;
    uint32_t start;
    uint32_t end;
    uint32_t base;

    bool is(uint32_t at, uint64_t classes) const { return otIsOf(data[at], classes); }
    bool isWholly(uint32_t at, uint64_t classes) const { return otIsWholly(data[at], classes); }
    bool hasPart(uint32_t at, OtPart part) const { return (data[at].mask & shape->plan->parts[part].mask) != 0; }
    uint32_t mask(OtPart part) const { return shape->plan->parts[part].mask; }
};

Syllable openSyllable(OtShape* shape, uint32_t start, uint32_t end) {
    const IndicScript& script = scriptOf(shape->plan->key.script);
    return Syllable{
        .shape = shape,
        .script = &script,
        .data = shape->glyphs.storage.data,
        .start = start,
        .end = end,
        .base = end,
    };
}

// ---------------------------------------------------------------------------------------------------------------------
// The first order

// Returns the end of the characters that make a repha, or the start of the syllable if none do.
uint32_t findRepha(const Syllable& syllable) {
    const OtGlyph* data = syllable.data;
    uint32_t start = syllable.start;
    uint32_t end = start;
    if (syllable.script->rephaMode == RephaMode_Character) {
        if (data[start].category == OtAksara_Repha)
            end = start + 1;
    } else if (syllable.mask(OtPart_Repha) != 0 && start + 3 <= syllable.end) {
        bool isExplicit = syllable.script->rephaMode == RephaMode_Explicit;
        const uint16_t glyphs[] = {data[start].id, data[start + 1].id, data[start + 2].id};
        bool mayForm = isExplicit ? syllable.is(start + 2, kJoiner) : !syllable.isWholly(start + 2, kJoiners);
        if (mayForm && (wouldApply(syllable.shape, OtPart_Repha, glyphs, 2) ||
                (isExplicit && wouldApply(syllable.shape, OtPart_Repha, glyphs, 3))))
            end = start + 2;
    }
    while (end != start && end < syllable.end && syllable.isWholly(end, kJoiners))
        ++end;
    return end;
}

// Finds the base: from the end, the first consonant that has no form below or after another, where one that has a form
// after must follow those below. Returns true if the syllable starts with a repha, which is no base.
bool findBase(Syllable* syllable) {
    const OtGlyph* data = syllable->data;
    uint32_t start = syllable->start;
    uint32_t limit = findRepha(*syllable);
    bool hasRepha = limit != start;
    if (hasRepha)
        syllable->base = start;
    bool hasBelow = false;
    for (uint32_t i = syllable->end; i-- > limit;) {
        if (syllable->isWholly(i, kConsonants)) {
            syllable->base = i;
            if (data[i].place != OtPlace_Below && (data[i].place != OtPlace_Post || hasBelow))
                break;
            hasBelow = hasBelow || data[i].place == OtPlace_Below;
        } else if (i > start && syllable->is(i, kJoiner) && syllable->is(i - 1, kHalant)) {
            // A joiner after a halant asks for a half form, so the consonants before it are no base.
            break;
        }
    }
    // A ra alone is the base itself.
    return hasRepha && (syllable->base != start || limit - start > 2);
}

// Moves the first halant after the base to after the last consonant, which is where the fonts of the first
// specification have it.
void moveHalant(const Syllable& syllable) {
    uint32_t halant = syllable.base + 1;
    while (halant < syllable.end && !syllable.is(halant, kHalant))
        ++halant;
    if (halant >= syllable.end)
        return;
    // Kannada does so only if there is no halant there already.
    uint64_t stops = syllable.script->script == PrScript_Knda ? kHalant : 0;
    uint32_t to = syllable.end - 1;
    while (to > halant && !syllable.isWholly(to, kConsonants) && !syllable.is(to, stops))
        --to;
    if (to > halant && !syllable.is(to, kHalant))
        otMoveGlyph(syllable.data, halant, to);
}

// Gives each glyph the place that it goes to.
void placeGlyphs(const Syllable& syllable, bool hasRepha) {
    OtGlyph* data = syllable.data;
    uint32_t start = syllable.start;
    uint32_t base = syllable.base;
    uint32_t end = syllable.end;
    for (uint32_t i = start; i < base; ++i)
        data[i].place = data[i].place < OtPlace_PreConsonant ? data[i].place : OtPlace(OtPlace_PreConsonant);
    if (base < end)
        data[base].place = OtPlace_Base;
    if (hasRepha)
        data[start].place = OtPlace_RaToBecomeReph;
    if (syllable.shape->plan->isOldIndic)
        moveHalant(syllable);

    OtPlace last = OtPlace_Start;
    for (uint32_t i = start; i < end; ++i) {
        if (syllable.is(i, kAttached)) {
            data[i].place = last;
            // But a halant does not go before the base with a vowel sign.
            for (uint32_t k = i; last == OtPlace_PreMatra && syllable.is(i, kHalant) && k > start; --k) {
                if (data[k - 1].place != OtPlace_PreMatra) {
                    data[i].place = data[k - 1].place;
                    break;
                }
            }
        } else if (data[i].place != OtPlace_Sign) {
            if (data[i].category == OtAksara_MPst && i > start && data[i - 1].category == OtAksara_SM)
                data[i - 1].place = data[i].place;
            last = data[i].place;
        }
    }

    // A consonant after the base takes what is between it and the consonant or vowel sign before it.
    uint32_t owner = base;
    for (uint32_t i = base + 1; i < end; ++i) {
        if (syllable.isWholly(i, kConsonants)) {
            for (uint32_t k = owner + 1; k < i; ++k) {
                if (data[k].place < OtPlace_Sign)
                    data[k].place = data[i].place;
            }
            owner = i;
        } else if (syllable.is(i, kSigns)) {
            owner = i;
        }
    }
}

// Merges the clusters of the glyphs from the base on that have traded places. The syllable of each is its place before
// the order was made.
void mergeMoved(const Syllable& syllable) {
    constexpr uint8_t kMerged = 0xff;
    OtGlyph* data = syllable.data;
    for (uint32_t i = syllable.base; i < syllable.end; ++i) {
        if (data[i].syllable == kMerged)
            continue;
        // The glyphs that took each other's places, one after the other, back to this one.
        uint32_t first = i;
        uint32_t last = i;
        for (uint32_t k = syllable.start + data[i].syllable; k != i;) {
            first = k < first ? k : first;
            last = k > last ? k : last;
            uint32_t next = syllable.start + data[k].syllable;
            data[k].syllable = kMerged;
            k = next;
        }
        first = first < syllable.base ? syllable.base : first;
        otGlyphsMergeInput(&syllable.shape->glyphs, first, last + 1);
    }
}

// Sorts the glyphs by their places, and finds the base again.
void sortGlyphs(Syllable* syllable) {
    OtGlyph* data = syllable->data;
    uint32_t start = syllable->start;
    uint32_t end = syllable->end;
    uint8_t number = data[start].syllable;
    for (uint32_t i = start; i < end; ++i)
        data[i].syllable = uint8_t(i - start);
    stableSortItems(Span<OtGlyph>(data + start, end - start),
        [](const OtGlyph& a, const OtGlyph& b) { return a.place < b.place; });

    uint32_t signs = end;
    uint32_t signsEnd = end;
    syllable->base = end;
    for (uint32_t i = start; i < end && syllable->base == end; ++i) {
        if (data[i].place == OtPlace_Base) {
            syllable->base = i;
        } else if (data[i].place == OtPlace_PreMatra) {
            signs = signs == end ? i : signs;
            signsEnd = i + 1;
        }
    }
    // The vowel signs before the base are drawn in the opposite order.
    if (signs + 1 < signsEnd)
        otReverseSigns(data, signs, signsEnd, kSigns);
    // What is before the base may move again, and its clusters are merged then.
    constexpr uint32_t kMostTracked = 127;
    if (syllable->shape->plan->isOldIndic || end - start > kMostTracked)
        otGlyphsMergeInput(&syllable->shape->glyphs, syllable->base, end);
    else
        mergeMoved(*syllable);
    for (uint32_t i = start; i < end; ++i)
        data[i].syllable = number;
}

// Gives each glyph the features of its place.
void selectFeatures(const Syllable& syllable) {
    OtGlyph* data = syllable.data;
    uint32_t start = syllable.start;
    uint32_t base = syllable.base;
    uint32_t end = syllable.end;
    bool isOld = syllable.shape->plan->isOldIndic;
    for (uint32_t i = start; i < end && data[i].place == OtPlace_RaToBecomeReph; ++i)
        data[i].mask |= syllable.mask(OtPart_Repha);
    uint32_t before = syllable.mask(OtPart_Half);
    if (!isOld && syllable.script->hasBelowBeforeBase)
        before |= syllable.mask(OtPart_Below);
    for (uint32_t i = start; i < base; ++i)
        data[i].mask |= before;
    uint32_t after = syllable.mask(OtPart_Below) | syllable.mask(OtPart_Above) | syllable.mask(OtPart_Post);
    for (uint32_t i = base + 1; i < end; ++i)
        data[i].mask |= after;

    // The first specification has a ra below a half form too, unless a joiner asks for its own half form.
    for (uint32_t i = start; isOld && syllable.script->script == PrScript_Deva && i + 1 < base; ++i) {
        if (data[i].category == OtAksara_Ra && syllable.is(i + 1, kHalant) &&
                (i + 2 == base || !syllable.is(i + 2, kJoiner))) {
            data[i].mask |= syllable.mask(OtPart_Below);
            data[i + 1].mask |= syllable.mask(OtPart_Below);
        }
    }

    // The first pair after the base that the font has a form of before the base.
    for (uint32_t i = base + 1; syllable.mask(OtPart_Prebase) != 0 && i + 1 < end; ++i) {
        const uint16_t glyphs[] = {data[i].id, data[i + 1].id};
        if (!wouldApply(syllable.shape, OtPart_Prebase, glyphs, 2))
            continue;
        data[i].mask |= syllable.mask(OtPart_Prebase);
        data[i + 1].mask |= syllable.mask(OtPart_Prebase);
        break;
    }

    // A non-joiner keeps the consonant before it from a half form.
    for (uint32_t i = start + 1; i < end; ++i) {
        if (!syllable.isWholly(i, otClassBit(OtAksara_ZWNJ)))
            continue;
        uint32_t k = i;
        do {
            data[--k].mask &= ~syllable.mask(OtPart_Half);
        } while (k > start && !syllable.isWholly(k, kConsonants));
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// The final order

// Finds the base among the forms that the consonants took. Returns true if a ra after it may have a form before it.
bool findFormedBase(Syllable* syllable) {
    OtGlyph* data = syllable->data;
    uint32_t start = syllable->start;
    uint32_t end = syllable->end;
    bool mayHavePrebase = syllable->mask(OtPart_Prebase) != 0;
    uint32_t base = start;
    while (base < end && data[base].place < OtPlace_Base)
        ++base;
    if (base < end) {
        uint32_t candidate = base + 1;
        while (mayHavePrebase && candidate < end && !syllable->hasPart(candidate, OtPart_Prebase))
            ++candidate;
        if (mayHavePrebase && candidate < end &&
                !((data[candidate].flags & OtGlyphFlag_Substituted) != 0 && otIsFormedLigature(data[candidate]))) {
            // The ra formed nothing, so it is the base itself.
            base = candidate;
            while (base < end && syllable->isWholly(base, kHalant))
                ++base;
            if (base < end)
                data[base].place = OtPlace_Base;
            mayHavePrebase = false;
        }
    }
    if (base < end && syllable->script->script == PrScript_Mlym) {
        // Past the consonants that formed nothing below the base.
        for (uint32_t i = base + 1; i < end; ++i) {
            while (i < end && syllable->isWholly(i, kJoiners))
                ++i;
            if (i == end || !syllable->isWholly(i, kHalant))
                break;
            ++i;
            while (i < end && syllable->isWholly(i, kJoiners))
                ++i;
            if (i < end && syllable->isWholly(i, kConsonants) && data[i].place == OtPlace_Below) {
                base = i;
                data[base].place = OtPlace_Base;
            }
        }
    }
    if (base < end && start < base && data[base].place > OtPlace_Base)
        --base;
    if (base == end && start < base && syllable->isWholly(base - 1, kJoiner))
        --base;
    while (base < end && start < base && syllable->isWholly(base, kHalant | otClassBit(OtAksara_N)))
        --base;
    syllable->base = base;
    return mayHavePrebase;
}

// Malayalam and Tamil have no half forms. Their glyphs for a consonant with a halant are letters, which a sign that is
// drawn before the base goes after.
bool hasHalfForms(const Syllable& syllable) {
    return syllable.script->script != PrScript_Mlym && syllable.script->script != PrScript_Taml;
}

// Moves the vowel signs before the base to after the last halant that is still seen, which ends the consonants that are
// drawn apart from the base.
void moveSigns(Syllable* syllable) {
    OtGlyph* data = syllable->data;
    OtGlyphs* glyphs = &syllable->shape->glyphs;
    uint32_t start = syllable->start;
    uint32_t end = syllable->end;
    uint32_t base = syllable->base;
    if (start + 1 >= end || start >= base)
        return;
    uint32_t to = base == end ? base - 2 : base - 1;
    if (hasHalfForms(*syllable)) {
        for (;;) {
            while (to > start && !syllable->isWholly(to, kSigns | kHalant))
                --to;
            if (!syllable->isWholly(to, kHalant) || data[to].place == OtPlace_PreMatra) {
                to = start;
                break;
            }
            // A joiner after the halant asks for a half form, which the sign goes before.
            if (to + 1 >= end || !syllable->is(to + 1, kJoiner) || to == start)
                break;
            --to;
        }
    }
    uint32_t mergeEnd = base + 1 < end ? base + 1 : end;
    if (to <= start || data[to].place == OtPlace_PreMatra) {
        for (uint32_t i = start; i < base; ++i) {
            if (data[i].place != OtPlace_PreMatra)
                continue;
            otGlyphsMergeInput(glyphs, i, mergeEnd);
            break;
        }
        return;
    }
    for (uint32_t i = to; i > start; --i) {
        if (data[i - 1].place != OtPlace_PreMatra)
            continue;
        if (i - 1 < syllable->base && syllable->base <= to)
            --syllable->base;
        otMoveGlyph(data, i - 1, to);
        mergeEnd = syllable->base + 1 < end ? syllable->base + 1 : end;
        // Merged after the move, because the sign was before them already.
        if (to < mergeEnd)
            otGlyphsMergeInput(glyphs, to, mergeEnd);
        --to;
    }
}

// Returns where the repha that starts the syllable goes.
uint32_t findRephaPlace(const Syllable& syllable) {
    const OtGlyph* data = syllable.data;
    uint32_t base = syllable.base;
    uint32_t end = syllable.end;
    // After the first halant that is still seen before the base, and the joiner that follows it.
    uint32_t to = syllable.start + 1;
    while (to < base && !syllable.isWholly(to, kHalant))
        ++to;
    if (to < base)
        return to + 1 < base && syllable.isWholly(to + 1, kJoiners) ? to + 1 : to;

    if (syllable.script->rephaPlace == OtPlace_AfterMain && base < end) {
        to = base;
        while (to + 1 < end && data[to + 1].place <= OtPlace_AfterMain)
            ++to;
        return to;
    }
    if (syllable.script->rephaPlace == OtPlace_AfterSub && base < end) {
        constexpr uint32_t kAfter = 1u << OtPlace_Post | 1u << OtPlace_AfterPost | 1u << OtPlace_Sign;
        to = base;
        while (to + 1 < end && (kAfter >> data[to + 1].place & 1) == 0)
            ++to;
        return to;
    }
    // At the end of the syllable, but before its signs.
    to = end - 1;
    while (to > syllable.start && data[to].place == OtPlace_Sign)
        --to;
    // A halant that ends a syllable with a vowel sign stays after the repha, which goes with the sign.
    if (syllable.isWholly(to, kHalant)) {
        for (uint32_t i = base + 1; i < to; ++i) {
            if (syllable.is(i, kSigns))
                --to;
        }
    }
    return to;
}

// Moves the repha after what it is drawn over, if the font made one.
void moveRepha(Syllable* syllable) {
    OtGlyph* data = syllable->data;
    uint32_t start = syllable->start;
    // A repha that is a character is one unless it is in a ligature.
    bool isFormed = (data[start].category == OtAksara_Repha) != otIsFormedLigature(data[start]);
    if (start + 1 >= syllable->end || data[start].place != OtPlace_RaToBecomeReph || !isFormed)
        return;
    uint32_t to = findRephaPlace(*syllable);
    otGlyphsMergeInput(&syllable->shape->glyphs, start, to + 1);
    otMoveGlyph(data, start, to);
    if (start < syllable->base && syllable->base <= to)
        --syllable->base;
}

// Moves the ra that the font has a form of before the base there.
void movePrebase(Syllable* syllable) {
    OtGlyph* data = syllable->data;
    uint32_t start = syllable->start;
    uint32_t from = syllable->base + 1;
    while (from < syllable->end && !syllable->hasPart(from, OtPart_Prebase))
        ++from;
    if (from >= syllable->end || !otIsFormedLigature(data[from]))
        return;
    uint32_t to = syllable->base;
    while (hasHalfForms(*syllable) && to > start && !syllable->isWholly(to - 1, kSigns | kHalant))
        --to;
    if (to > start && syllable->isWholly(to - 1, kHalant) && syllable->isWholly(to, kJoiners))
        ++to;
    otGlyphsMergeInput(&syllable->shape->glyphs, to, from + 1);
    otMoveGlyph(data, from, to);
    if (to <= syllable->base && syllable->base < from)
        ++syllable->base;
}

// Returns true if the character goes on with a word that a letter after it is in.
bool isInWord(uint32_t codePoint) {
    PrUnicodeGeneralCategory category = prUnicodeGeneralCategory(codePoint);
    return category <= PrUnicodeGeneralCategory_EnclosingMark || category >= PrUnicodeGeneralCategory_Format;
}

} // namespace

void otIndicPlaceConsonants(OtShape* shape) {
    uint16_t halant = otFaceGlyph(shape->face, scriptOf(shape->plan->key.script).halant);
    OtGlyph* data = shape->glyphs.storage.data;
    for (uint32_t i = 0; halant != 0 && i < shape->glyphs.end; ++i) {
        if (data[i].place != OtPlace_Base)
            continue;
        // The glyph's page is made, since its lookups were read.
        OtPlanGlyph* page = shape->plan->pages.data[data[i].id / kOtPageSize];
        uint8_t& place = page[data[i].id % kOtPageSize].consonantPlace;
        if (place == OtPlace_Start)
            place = placeOf(shape, data[i].id, halant);
        data[i].place = place;
    }
}

void otIndicReorder(OtShape* shape, uint32_t start, uint32_t end) {
    Syllable syllable = openSyllable(shape, start, end);
    // Kannada text from before the joiner's place was settled has it after the halant.
    if (syllable.script->script == PrScript_Knda && start + 3 <= end &&
            syllable.isWholly(start, otClassBit(OtAksara_Ra)) && syllable.isWholly(start + 1, kHalant) &&
            syllable.isWholly(start + 2, kJoiner)) {
        otGlyphsMergeInput(&shape->glyphs, start + 1, start + 3);
        otMoveGlyph(syllable.data, start + 2, start + 1);
    }
    bool hasRepha = findBase(&syllable);
    placeGlyphs(syllable, hasRepha);
    sortGlyphs(&syllable);
    selectFeatures(syllable);
}

void otIndicReorderFinal(OtShape* shape, uint32_t start, uint32_t end) {
    Syllable syllable = openSyllable(shape, start, end);
    OtGlyph* data = syllable.data;
    uint16_t halant = otFaceGlyph(shape->face, syllable.script->halant);
    for (uint32_t i = start; halant != 0 && i < end; ++i) {
        // A halant that was put in a ligature and taken out of it again is a halant.
        constexpr OtGlyphFlags kBoth = OtGlyphFlag_Ligated | OtGlyphFlag_Multiplied;
        if (data[i].id != halant || (data[i].flags & kBoth) != kBoth)
            continue;
        data[i].category = OtAksara_H;
        data[i].flags &= OtGlyphFlags(~kBoth);
    }
    bool mayHavePrebase = findFormedBase(&syllable);
    moveSigns(&syllable);
    moveRepha(&syllable);
    if (mayHavePrebase)
        movePrebase(&syllable);

    // A vowel sign that starts a word has a form of its own.
    if (data[start].place == OtPlace_PreMatra && (start == 0 || !isInWord(data[start - 1].codePoint)))
        data[start].mask |= syllable.mask(OtPart_Initial);
}

} // namespace pr_impl
