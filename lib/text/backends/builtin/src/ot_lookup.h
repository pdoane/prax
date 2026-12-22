// What the lookups of GSUB and GPOS share: which glyphs a lookup sees, matching sequences of them, and contextual rules
// (https://learn.microsoft.com/typography/opentype/spec/chapter2#sequence-context-table).

#pragma once

#include "pr/base.h"

#include "text/backends/builtin/src/ot_shape.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct OtApply;

// Stands for no glyph. The ids of glyphs are smaller.
constexpr uint16_t kOtNoGlyph = 0xffff;

// The glyphs on each side of one that a lookup sees, or kOtNoGlyph where there is none in the syllable.
struct OtNeighbours {
    uint16_t before;            // zero for a ligature, which does not depend on it
    uint16_t after;
    bool isCertain;             // false if matching may pass over one of them
    bool isMatched;             // a rule or ligature has matched them, or may have
};

// Applies a subtable at the next glyph, whose index in its coverage is `index`, and moves past the glyphs that it
// consumed. Returns false, and does neither, if the subtable does not apply there.
using OtApplyFn = bool (*)(OtApply* apply, const OtSubtable& subtable, uint32_t index);

// The application of a table's lookups to a run. The current glyph is the next of the run's glyphs. Positioning removes
// no glyph, so its glyphs are done and next at once.
struct OtApply {
    OtShape* shape;
    OtApplyFn applyFn;                  // for the types of lookup that the table does not share
    OtLayout layout;

    // The lookup being applied, and how it sees the glyphs.
    OtLookup* lookup;
    uint32_t mask;                      // its input is of glyphs whose mask has one of these bits
    OtTraits inputTraits;               // an ignorable glyph with one of these is not passed over in its input
    OtTraits contextTraits;             // or in the context of its input
    uint8_t syllables;                  // the bits of OtGlyph::syllable that the glyphs it matches share
    bool isRandom;
    uint32_t nesting;

    // The glyphs that the lookup matched, the current one first, and the count of the components in them, where a
    // ligature has as many as it was made of.
    uint32_t matches[kOtMaxMatch];
    uint32_t componentCount;

    // The last glyph that is not a mark before `basesEnd`, or UINT32_MAX for none, so that a run of marks finds its
    // base once.
    uint32_t base;
    uint32_t basesEnd;

    OtNeighbours neighbours;            // of the current glyph, as a lookup that matches neighbours applies
};

// Starts applying a lookup of the plan.
void otApplySetLookup(OtApply* apply, const OtPlanLookup& lookup);

// Returns the next glyph where the lookup, which is the current one, may apply, from the current one on, or the end of
// the glyphs.
uint32_t otApplyNextStart(const OtApply* apply, const OtPlanLookup& lookup);

// Applies the first subtable of the current lookup that applies at the current glyph. Returns false if none does.
bool otApplyLookup(OtApply* apply);

// Returns true if the lookup filters the mark `glyph` out by its attachment class or its filtering set.
bool otApplyFiltersMark(const OtApply* apply, const OtGlyph& glyph);

// Returns true if the lookup does not see the glyph, by the flags of the lookup.
inline bool otApplyIgnores(const OtApply* apply, const OtGlyph& glyph) {
    OtLookupFlags flags = apply->lookup->flags;
    if ((glyph.flags & flags & OtLookupFlag_IgnoreAll) != 0)
        return true;
    constexpr OtLookupFlags kFilters = OtLookupFlag_MarkFilteringSet | OtLookupFlag_MarkAttachmentClass;
    return (glyph.flags & OtGlyphFlag_Mark) != 0 && (flags & kFilters) != 0 && otApplyFiltersMark(apply, glyph);
}

// Returns true if the glyph is a default ignorable that matching passes over if it does not match: one with none of
// `traits`.
inline bool otPassesOver(const OtGlyph& glyph, OtTraits traits) {
    return (glyph.traits & (OtTrait_Ignorable | traits)) == OtTrait_Ignorable;
}

// Returns true if the two glyphs are in one syllable, or the lookup sees no syllables.
inline bool otApplySharesSyllable(const OtApply* apply, const OtGlyph& a, const OtGlyph& b) {
    return ((a.syllable ^ b.syllable) & apply->syllables) == 0;
}

// Returns true if the glyph is in the syllable of the current one, or the lookup sees no syllables.
inline bool otApplyIsInSyllable(const OtApply* apply, const OtGlyph& glyph) {
    const OtGlyphs& glyphs = apply->shape->glyphs;
    return otApplySharesSyllable(apply, glyph, glyphs.storage.data[glyphs.next]);
}

// Moves `*at` to the next glyph that the lookup sees after it. Returns false if there is none that the lookup applies
// to.
inline bool otApplyNext(const OtApply* apply, uint32_t* at) {
    const OtGlyphs& glyphs = apply->shape->glyphs;
    for (uint32_t i = *at + 1; i < glyphs.end; ++i) {
        const OtGlyph& glyph = glyphs.storage.data[i];
        if (otApplyIgnores(apply, glyph) || otPassesOver(glyph, apply->inputTraits))
            continue;
        *at = i;
        return (glyph.mask & apply->mask) != 0;
    }
    return false;
}

// Matches `count` glyphs of input, of which the current one has matched, by calling `matches(k, glyph)` for each other,
// where `k` counts from one. Fills OtApply::matches and OtApply::componentCount.
template <typename Matches>
bool otApplyMatchInput(OtApply* apply, uint32_t count, Matches matches);

// Returns true if the glyphs before the current one, and those from `from` on, are covered by the `count` coverage
// tables whose offsets are at byte `at` of the table. The first is the nearest to the current glyph.
bool otApplyMatchBefore(OtApply* apply, OtTable table, uint32_t at, uint32_t count);
bool otApplyMatchAfter(OtApply* apply, OtTable table, uint32_t at, uint32_t count, uint32_t from);

// Returns true if the lookup of GSUB would apply to `glyphs` if they were a whole run. `isBare` leaves out the rules
// that need context around them.
bool otLookupWouldApply(const OtLookup* lookup, const uint16_t* glyphs, uint32_t count, bool isBare);

// ---------------------------------------------------------------------------------------------------------------------
// Ligatures

// Returns the number of the ligature that the glyph is or is on, or zero.
inline uint32_t otLigatureNumber(const OtGlyph& glyph) {
    return glyph.ligature >> 5;
}

// Returns the component of its ligature that the glyph is on, counting from one, or zero for none.
inline uint32_t otLigatureComponent(const OtGlyph& glyph) {
    return (glyph.ligature & kOtLigatureSelf) != 0 ? 0 : glyph.ligature & 0xf;
}

// Returns the count of components that the glyph was made of.
inline uint32_t otLigatureCount(const OtGlyph& glyph) {
    bool isLigature = (glyph.flags & OtGlyphFlag_Ligature) != 0 && (glyph.ligature & kOtLigatureSelf) != 0;
    return isLigature ? glyph.ligature & 0xf : 1;
}

// Returns the count of components that the glyph adds to a ligature that takes it. The pieces of a glyph that a
// substitution split count as one.
inline uint32_t otLigatureAdded(const OtGlyph& glyph) {
    bool isPiece = (glyph.flags & OtGlyphFlag_Multiplied) != 0 && otLigatureComponent(glyph) != 0;
    return isPiece ? 0 : otLigatureCount(glyph);
}

// Returns true if the glyph is a mark.
inline bool otIsMark(const OtGlyph& glyph) {
    return (glyph.flags & OtGlyphFlag_Mark) != 0;
}

// Matches each glyph that the lookup sees in turn, past those that it does not.
template <typename Matches>
bool otApplyMatchInput(OtApply* apply, uint32_t count, Matches matches) {
    const OtGlyphs& glyphs = apply->shape->glyphs;
    const OtGlyph* data = glyphs.storage.data;
    const OtGlyph& first = data[glyphs.next];
    apply->matches[0] = glyphs.next;
    apply->componentCount = otLigatureCount(first);
    if (count > kOtMaxMatch)
        return false;
    uint32_t number = otLigatureNumber(first);
    uint32_t component = otLigatureComponent(first);
    bool mayCross = false;
    uint32_t at = glyphs.next;
    for (uint32_t k = 1; k < count; ++k) {
        for (;;) {
            if (++at >= glyphs.end)
                return false;
            const OtGlyph& glyph = data[at];
            if (otApplyIgnores(apply, glyph))
                continue;
            if ((glyph.mask & apply->mask) != 0 && otApplyIsInSyllable(apply, glyph) && matches(k, glyph))
                break;
            if (!otPassesOver(glyph, apply->inputTraits))
                return false;
        }
        const OtGlyph& glyph = data[at];
        apply->matches[k] = at;
        apply->componentCount += otLigatureAdded(glyph);
        uint32_t ownNumber = otLigatureNumber(glyph);
        uint32_t ownComponent = otLigatureComponent(glyph);
        if (number != 0 && component != 0) {
            // Marks on different components of a ligature do not match together, unless the lookup ignores the ligature
            // itself.
            if (mayCross || (ownNumber == number && ownComponent == component))
                continue;
            uint32_t i = glyphs.done;
            while (i > 0 && otLigatureNumber(data[i - 1]) == number && otLigatureComponent(data[i - 1]) != 0)
                --i;
            mayCross = i > 0 && otLigatureNumber(data[i - 1]) == number && otApplyIgnores(apply, data[i - 1]);
            if (!mayCross)
                return false;
        } else if (ownNumber != 0 && ownComponent != 0 && ownNumber != number) {
            // A glyph that is on no ligature matches with marks on itself, but on no other.
            return false;
        }
    }
    return true;
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
