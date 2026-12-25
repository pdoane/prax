// Values: the words that groups hold, and the compound values a tree interns for the words that name them.

#pragma once

#include "pr/bitset.h"
#include "pr/font.h"
#include "pr/hash_index.h"
#include "pr/layout_value.h"
#include "pr/mem.h"
#include "pr/raw_array.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A compound value: a calculation of lengths and percentages, which reads the base it resolves against.
struct LayoutCompound {
    PrLayoutCalcNode* PR_NULLABLE nodes;   // null while the entry is free
    uint32_t count;
    uint32_t hash;
    uint32_t references;            // number of group entries whose words name it
};

// The number of compound values that a tree's styles may hold: as many as a word's index can name.
constexpr uint32_t kLayoutCompoundsMax = 1u << 23;

// The compound values of a tree's styles. An index names its entry until the entry is freed.
struct LayoutCompounds {
    RawArray<LayoutCompound> entries;
    RawArray<uint32_t> free;           // freed indices, which interning reuses
    HashIndex index;
    RawArray<uint32_t> candidates;     // same as LayoutTable::candidates
};

// Returns the length of the sizing keyword that a basis is, or auto for a basis that is not a keyword.
inline PrLayoutLength layoutSizeBasisLength(PrLayoutSizeBasis basis) {
    switch (basis) {
        case PrLayoutSizeBasis_Stretch:     return prLayoutLengthStretch();
        case PrLayoutSizeBasis_MinContent:  return prLayoutLengthMinContent();
        case PrLayoutSizeBasis_MaxContent:  return prLayoutLengthMaxContent();
        case PrLayoutSizeBasis_FitContent:  return prLayoutLengthFitContent();
        case PrLayoutSizeBasis_Content:     return prLayoutLengthContent();
        default:                            return prLayoutLengthAuto();
    }
}

// Returns the basis of a length that is a compound, or PrLayoutSizeBasis_None for any other length.
inline PrLayoutSizeBasis layoutLengthBasis(PrLayoutLength length) {
    if ((length.bits & 15u) != 7u)
        return PrLayoutSizeBasis_None;
    return prLayoutWordCompoundBasis(length.bits);
}

// Returns true if a length is a calc-size() based on a sizing keyword, whose size its basis gives. The classifiers
// below run on every size that layout reads, so each tests the word's bits without decoding its kind: a compound's low
// bits are 0111 and a keyword's are 11111 (PrLayoutWordKind).
inline bool layoutLengthIsSized(PrLayoutLength length) {
    return (length.bits & 15u) == 7u && prLayoutWordCompoundBasis(length.bits) >= PrLayoutSizeBasis_Auto;
}

// Returns true if a length is a calc-size() based on `basis`.
inline bool layoutLengthIsSizedBy(PrLayoutLength length, PrLayoutSizeBasis basis) {
    return (length.bits & 15u) == 7u && prLayoutWordCompoundBasis(length.bits) == basis;
}

// Returns the keyword that a calc-size() based on a sizing keyword acts as for every purpose but its size
// (css-values-5/#calc-size), or `length` itself if it is any other length.
inline PrLayoutLength layoutLengthActsAs(PrLayoutLength length) {
    return layoutLengthIsSized(length) ? layoutSizeBasisLength(prLayoutWordCompoundBasis(length.bits)) : length;
}

// Returns true if a length is auto, none or stretch, or none of the keywords: pixels, a percentage or a compound. A
// calc-size() counts as the keyword it is based on (layoutLengthActsAs).
inline bool layoutLengthIsAuto(PrLayoutLength length) {
    return length.bits == prLayoutLengthAuto().bits || layoutLengthIsSizedBy(length, PrLayoutSizeBasis_Auto);
}
inline bool layoutLengthIsNone(PrLayoutLength length) {
    return length.bits == prLayoutLengthNone().bits;
}
inline bool layoutLengthIsStretch(PrLayoutLength length) {
    return length.bits == prLayoutLengthStretch().bits || layoutLengthIsSizedBy(length, PrLayoutSizeBasis_Stretch);
}
// Returns true if a length is min-content, max-content or fit-content, which size a box from its content.
inline bool layoutLengthIsContentBased(PrLayoutLength length) {
    if (length.bits == prLayoutLengthMinContent().bits || length.bits == prLayoutLengthMaxContent().bits ||
            length.bits == prLayoutLengthFitContent().bits)
        return true;
    if ((length.bits & 15u) != 7u)
        return false;
    PrLayoutSizeBasis basis = prLayoutWordCompoundBasis(length.bits);
    return basis == PrLayoutSizeBasis_MinContent || basis == PrLayoutSizeBasis_MaxContent ||
        basis == PrLayoutSizeBasis_FitContent;
}
inline bool layoutLengthIsFixed(PrLayoutLength length) {
    return (length.bits & 31u) != 31u && !layoutLengthIsSized(length);
}

// Returns true if every index below `count` for which `unreferenced` holds is among `candidates`, as
// LayoutTable::candidates requires of a table's list of the entries that a collect frees.
template <typename Unreferenced>
bool layoutCandidatesCover(const RawArray<uint32_t>& candidates, uint32_t count, Unreferenced unreferenced) {
    RawArray<uint64_t> listed{};
    listed.resize(uint32_t(bitsetWords(count)));
    prMemZero(listed.data, listed.count * sizeof(uint64_t));
    for (uint32_t k = 0; k < candidates.count; ++k)
        bitsetSet(listed.data, candidates.data[k]);
    bool covered = true;
    for (uint32_t i = 0; i < count && covered; ++i)
        covered = !unreferenced(i) || bitsetTest(listed.data, i);
    listed.reset();
    return covered;
}

// Interns the calculation of `count` nodes based on `basis`, as prLayoutLengthIntern defines for a basis of
// PrLayoutSizeBasis_None and prLayoutLengthInternSize for any other.
PrLayoutLength layoutCompoundsIntern(LayoutCompounds* compounds, PrLayoutSizeBasis basis, const PrLayoutCalcNode* nodes,
    uint32_t count);

// Returns the units that the compound word `word` computes against `base`, as layoutLengthResolve defines.
PrLayoutUnit layoutCompoundResolve(const LayoutCompounds* compounds, uint32_t word, PrLayoutUnit base);

// Returns the units that the calc-size() compound at `index` computes to, as layoutLengthSized defines.
PrLayoutUnit layoutCompoundSized(const LayoutCompounds* compounds, uint32_t index, PrLayoutUnit base, PrLayoutUnit size);

// Adds `delta` to the references of the compound that `word` names, if it names one.
void layoutCompoundsCount(LayoutCompounds* compounds, uint32_t word, uint32_t delta);

// Frees the compounds that no group names, of those listed as candidates.
void layoutCompoundsCollect(LayoutCompounds* compounds);

// Returns true if every live compound that no group names is listed as a candidate.
bool layoutCompoundsVerify(const LayoutCompounds* compounds);

// Frees every compound and the table's memory.
void layoutCompoundsReset(LayoutCompounds* compounds);

// Returns the units that `length` resolves to against `base`. Pixels need no base, a percentage scales it, and a
// compound computes with it. A calc-size() based on `any` resolves its percentages against zero if `base` is negative,
// and one based on a percentage reads all of `base` as its size. A keyword, and a calc-size() based on one, are zero.
inline PrLayoutUnit layoutLengthResolve(const LayoutCompounds* compounds, PrLayoutLength length, PrLayoutUnit base) {
    switch (prLayoutWordKind(length.bits)) {
        case PrLayoutWordKind_Px:
            return prLayoutWordPxValue(length.bits);
        case PrLayoutWordKind_Percent: {
            int64_t scaled = int64_t(base.raw) * (int32_t(length.bits) >> 2) / (int64_t(100) * 65536);
            return PrLayoutUnit{scaled > INT32_MAX ? INT32_MAX : scaled < INT32_MIN ? INT32_MIN : int32_t(scaled)};
        }
        case PrLayoutWordKind_Compound:
            return layoutCompoundResolve(compounds, length.bits, base);
        default:
            return PrLayoutUnit{0};
    }
}

// Returns the units that a calc-size() based on a sizing keyword computes to, with `size` as what its keyword gives and
// its percentages of `base`, or of zero if `base` is negative (css-values-5/#resolving-calc-size). Any other length is
// `size`.
inline PrLayoutUnit layoutLengthSized(const LayoutCompounds* compounds, PrLayoutLength length, PrLayoutUnit size,
        PrLayoutUnit base) {
    if (!layoutLengthIsSized(length))
        return size;
    return layoutCompoundSized(compounds, prLayoutWordCompoundIndex(length.bits), base, size);
}

// Returns true if a baseline shift is one of its keywords, rather than a raise.
inline bool layoutBaselineShiftIsKeyword(PrLayoutBaselineShift shift) {
    if (prLayoutWordKind(shift.bits) != PrLayoutWordKind_Keyword)
        return false;
    PrLayoutKeyword keyword = prLayoutWordKeywordValue(shift.bits);
    return keyword >= PrLayoutKeyword_Sub && keyword <= PrLayoutKeyword_Bottom;
}

// Returns the units by which a baseline shift that is not a keyword raises its box. Its percentages are of
// `lineHeight`.
inline PrLayoutUnit layoutBaselineShiftRaise(const LayoutCompounds* compounds, PrLayoutBaselineShift shift,
        PrLayoutUnit lineHeight) {
    return layoutLengthResolve(compounds, PrLayoutLength{shift.bits}, lineHeight);
}

// Returns the height of a line of a font of size `size`, or `normal` if the line height is normal.
inline PrLayoutUnit layoutLineHeight(PrLayoutLineHeight height, PrLayoutUnit size, PrLayoutUnit normal) {
    switch (prLayoutWordKind(height.bits)) {
        case PrLayoutWordKind_Number:
            return prLayoutUnitFromPxDouble(double(prLayoutWordNumberValue(height.bits)) *
                prLayoutUnitToPxDouble(size));
        case PrLayoutWordKind_Px:
            return prLayoutWordPxValue(height.bits);
        default:
            return normal;
    }
}

// Returns true if a line height is normal, which the font gives.
inline bool layoutLineHeightIsNormal(PrLayoutLineHeight height) {
    return height.bits == prLayoutLineHeightNormal().bits;
}

// Returns true if `length` reads the base it resolves against: a percentage, or a compound that holds one or whose
// calc-size() basis is one.
inline bool layoutLengthReadsBase(PrLayoutLength length) {
    return (length.bits & 3u) == 1u || ((length.bits & 15u) == 7u && prLayoutWordCompoundReadsBase(length.bits));
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
