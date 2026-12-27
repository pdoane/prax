// Contextual rules: sequences of glyphs that apply other lookups at their positions.

#include "text/backends/builtin/src/ot_lookup.h"

#include "pr/mem.h"

namespace pr_impl {

namespace {

// How a rule names the glyphs that it matches.
enum {
    MatchKind_Glyph,
    MatchKind_Class,            // by their class
    MatchKind_Coverage,         // by the offset of a coverage table
};
typedef uint8_t MatchKind;

// A sequence of 16-bit values that name glyphs, and the table that gives them meaning: the class definition, or the
// table that the offsets of coverage tables are from.
struct Sequence {
    OtTable values;
    OtTable meaning;
    uint32_t count;
    MatchKind kind;

    bool matches(uint32_t index, uint16_t glyph) const {
        uint16_t value = values.uint16At(uint64_t(index) * 2);
        switch (kind) {
            case MatchKind_Glyph:
                return glyph == value;
            case MatchKind_Class:
                return otClass(meaning, glyph) == value;
            default:
                return otCovers(meaning.from(value), glyph);
        }
    }
};

// A rule: the sequences that it matches, and the lookups that it then applies.
struct Rule {
    Sequence before;            // from the nearest to the input on
    Sequence input;             // after its first glyph, which has matched
    Sequence after;
    OtTable records;            // an index into the input, then the index of a lookup, for each
    uint32_t recordCount;
};

bool matchBefore(OtApply* apply, const Sequence& sequence) {
    const OtGlyph* data = apply->shape->glyphs.storage.data;
    uint32_t at = apply->shape->glyphs.done;
    for (uint32_t k = 0; k < sequence.count; ++k) {
        for (;;) {
            if (at-- == 0)
                return false;
            if (otApplyIgnores(apply, data[at]))
                continue;
            if (otApplyIsInSyllable(apply, data[at]) && sequence.matches(k, data[at].id))
                break;
            if (!otPassesOver(data[at], apply->contextTraits))
                return false;
        }
    }
    return true;
}

bool matchAfter(OtApply* apply, const Sequence& sequence, uint32_t from) {
    const OtGlyph* data = apply->shape->glyphs.storage.data;
    uint32_t end = apply->shape->glyphs.end;
    uint32_t at = from;
    for (uint32_t k = 0; k < sequence.count; ++k) {
        for (;; ++at) {
            if (at >= end)
                return false;
            if (otApplyIgnores(apply, data[at]))
                continue;
            if (otApplyIsInSyllable(apply, data[at]) && sequence.matches(k, data[at].id))
                break;
            if (!otPassesOver(data[at], apply->contextTraits))
                return false;
        }
        ++at;
    }
    return true;
}

// Makes the glyph `position` the current one, where positions count the glyphs that are done and then those to come.
void moveTo(OtGlyphs& glyphs, uint32_t position) {
    if (position >= glyphs.done) {
        uint32_t count = position - glyphs.done;
        otGlyphsKeep(&glyphs, count < glyphs.remaining() ? count : glyphs.remaining());
        return;
    }
    uint32_t count = glyphs.done - position;
    glyphs.done -= count;
    glyphs.next -= count;
    if (glyphs.done != glyphs.next) {
        OtGlyph* data = glyphs.storage.data;
        prMemMove(data + glyphs.next, data + glyphs.done, size_t(count) * sizeof(OtGlyph));
    }
}

// Applies the lookup `index` of the table at the current glyph, as part of the current lookup.
bool applyNested(OtApply* apply, uint16_t index) {
    OtLookup* lookup = otFaceLookup(apply->shape->face, apply->layout, index);
    if (lookup == nullptr || apply->nesting == kOtMaxNesting || apply->shape->glyphs.remaining() == 0)
        return false;
    OtLookup* outer = apply->lookup;
    apply->lookup = lookup;
    ++apply->nesting;
    bool applied = otApplyLookup(apply);
    --apply->nesting;
    apply->lookup = outer;
    return applied;
}

// Applies the lookups of a rule that matched `count` glyphs of input, and moves past the input.
void applyRecords(OtApply* apply, const Rule& rule, uint32_t count) {
    OtGlyphs& glyphs = apply->shape->glyphs;
    // The positions of the input, and the position after it, in the count of moveTo, which the lookups change as they
    // add and remove glyphs.
    uint32_t positions[kOtMaxMatch];
    uint32_t gap = glyphs.next - glyphs.done;
    for (uint32_t i = 0; i < count; ++i)
        positions[i] = apply->matches[i] - gap;
    uint32_t end = positions[count - 1] + 1;
    for (uint32_t i = 0; i < rule.recordCount && apply->shape->budget > 0; ++i) {
        uint16_t index = rule.records.uint16At(uint64_t(i) * 4);
        uint32_t total = glyphs.done + glyphs.remaining();
        if (index >= count || positions[index] >= total)
            continue;
        moveTo(glyphs, positions[index]);
        --apply->shape->budget;
        if (!applyNested(apply, rule.records.uint16At(uint64_t(i) * 4 + 2)))
            continue;
        // The positions after the one that a lookup changed the length at move. Added glyphs take positions after it,
        // and removed ones take away the positions that follow it.
        int32_t change = int32_t(glyphs.done + glyphs.remaining()) - int32_t(total);
        if (change == 0)
            continue;
        if (int32_t(end) + change < int32_t(positions[index])) {
            change = int32_t(positions[index]) - int32_t(end);
            end = positions[index];
        } else {
            end = uint32_t(int32_t(end) + change);
        }
        uint32_t following = index + 1u;
        if (change > 0) {
            uint32_t added = uint32_t(change);
            if (count + added > kOtMaxMatch)
                break;
            for (uint32_t k = count; k-- > following;)
                positions[k + added] = positions[k] + added;
            for (uint32_t k = following; k < following + added; ++k)
                positions[k] = positions[k - 1] + 1;
            count += added;
        } else {
            uint32_t removed = uint32_t(-change);
            if (removed > count - following)
                removed = count - following;
            for (uint32_t k = following; k + removed < count; ++k)
                positions[k] = positions[k + removed] - removed;
            count -= removed;
        }
    }
    moveTo(glyphs, end);
}

// Returns the neighbours of the glyph `at` of the input, before which the input from the current glyph on goes to the
// output.
OtNeighbours findNeighbours(const OtApply* apply, uint32_t at) {
    const OtGlyphs& glyphs = apply->shape->glyphs;
    const OtGlyph* data = glyphs.storage.data;
    const OtGlyph& glyph = data[at];
    OtNeighbours out{.after = kOtNoGlyph, .isCertain = true};
    if (apply->lookup->type != OtLookupType_Ligature) {
        out.before = kOtNoGlyph;
        for (uint32_t i = at;;) {
            i = i == glyphs.next ? glyphs.done : i;
            if (i-- == 0)
                break;
            if (otApplyIgnores(apply, data[i]))
                continue;
            out.isCertain = (data[i].traits & OtTrait_Ignorable) == 0;
            if (otApplySharesSyllable(apply, data[i], glyph))
                out.before = data[i].id;
            break;
        }
    }
    for (uint32_t i = at + 1; i < glyphs.end; ++i) {
        if (otApplyIgnores(apply, data[i]))
            continue;
        out.isCertain = out.isCertain && (data[i].traits & OtTrait_Ignorable) == 0;
        if (otApplySharesSyllable(apply, data[i], glyph))
            out.after = data[i].id;
        break;
    }
    return out;
}

// A place in the cache of those that the current lookup does not match at.
struct UnmatchedPlace {
    uint64_t* entry;
    uint64_t key;
};

UnmatchedPlace unmatchedPlace(const OtApply* apply, const OtNeighbours& neighbours, uint16_t glyph) {
    uint64_t key = uint64_t(apply->lookup->number) << 48 | uint64_t(neighbours.before) << 32 | uint32_t(glyph) << 16 |
        neighbours.after;
    uint64_t* unmatched = apply->shape->face->layouts[apply->layout].unmatched;
    return UnmatchedPlace{&unmatched[key * 0x9e3779b97f4a7c15u >> (64 - kOtUnmatchedBits)], key};
}

bool matchesFirst(const Sequence& sequence, uint16_t glyph) {
    return sequence.count == 0 || (glyph != kOtNoGlyph && sequence.matches(0, glyph));
}

bool applyRule(OtApply* apply, const Rule& rule) {
    OtNeighbours& neighbours = apply->neighbours;
    --apply->shape->budget;
    // Most rules fail at the glyphs next to the first.
    if (neighbours.isCertain) {
        const Sequence& following = rule.input.count != 0 ? rule.input : rule.after;
        if (!matchesFirst(following, neighbours.after) || !matchesFirst(rule.before, neighbours.before))
            return false;
    }
    neighbours.isMatched = true;
    bool matched = otApplyMatchInput(apply, rule.input.count + 1,
        [&](uint32_t k, const OtGlyph& glyph) { return rule.input.matches(k - 1, glyph.id); });
    if (!matched)
        return false;
    if (!matchAfter(apply, rule.after, apply->matches[rule.input.count] + 1) || !matchBefore(apply, rule.before))
        return false;
    applyRecords(apply, rule, rule.input.count + 1);
    return true;
}

// Reads the rule at `table`, whose glyphs are named by `kind`. The meanings are those of the values before, in and
// after its input. A rule of a rule set leaves the first glyph of the input out, and a subtable of format 3, which is a
// rule itself, lists it.
Rule readRule(OtTable table, bool isChained, MatchKind kind, const OtTable meanings[3]) {
    Rule rule{};
    rule.before.kind = kind;
    rule.input.kind = kind;
    rule.after.kind = kind;
    rule.before.meaning = meanings[0];
    rule.input.meaning = meanings[1];
    rule.after.meaning = meanings[2];
    bool listsFirst = kind == MatchKind_Coverage;
    uint64_t at = 0;
    if (isChained) {
        rule.before.count = table.uint16At(at);
        rule.before.values = table.from(at + 2);
        at += 2 + uint64_t(rule.before.count) * 2;
    }
    uint32_t count = table.uint16At(at);
    at += 2;
    if (!isChained) {
        rule.recordCount = table.uint16At(at);
        at += 2;
    }
    uint32_t following = count != 0 ? count - 1 : 0;
    if (listsFirst && count != 0)
        at += 2;
    rule.input.count = following;
    rule.input.values = table.from(at);
    at += uint64_t(following) * 2;
    if (isChained) {
        rule.after.count = table.uint16At(at);
        rule.after.values = table.from(at + 2);
        at += 2 + uint64_t(rule.after.count) * 2;
        rule.recordCount = table.uint16At(at);
        at += 2;
    }
    rule.records = table.from(at);
    return rule;
}

// Calls `use` with each rule that the contextual subtable has for a glyph, whose index in its coverage is `index`,
// until one returns true. Returns false if none does.
template <typename Use>
bool useRules(const OtSubtable& subtable, uint16_t glyph, uint32_t index, Use use) {
    bool isChained = subtable.type == OtLookupType_ChainedContext;
    OtTable table = subtable.table;
    if (subtable.format == 3) {
        const OtTable meanings[3] = {table, table, table};
        return use(readRule(table.from(2), isChained, MatchKind_Coverage, meanings));
    }
    // Rules in sets, by the first glyph of their input, or by its class.
    OtTable meanings[3] = {};
    MatchKind kind = MatchKind_Glyph;
    uint32_t sets = 4;
    if (subtable.format == 2) {
        kind = MatchKind_Class;
        if (isChained) {
            meanings[0] = table.follow16(4);
            meanings[1] = table.follow16(6);
            meanings[2] = table.follow16(8);
            sets = 10;
        } else {
            meanings[1] = table.follow16(4);
            sets = 6;
        }
        index = otClass(meanings[1], glyph);
    } else if (subtable.format != 1) {
        return false;
    }
    if (index >= table.uint16At(sets))
        return false;
    OtTable set = table.follow16(sets + 2 + uint64_t(index) * 2);
    uint32_t count = set.uint16At(0);
    for (uint32_t i = 0; i < count; ++i) {
        OtTable rule = set.follow16(2 + uint64_t(i) * 2);
        if (rule.size != 0 && use(readRule(rule, isChained, kind, meanings)))
            return true;
    }
    return false;
}

// Returns true if a ligature of the set is of exactly `glyphs`.
bool hasLigature(OtTable set, const uint16_t* glyphs, uint32_t count) {
    uint32_t setCount = set.uint16At(0);
    for (uint32_t i = 0; i < setCount; ++i) {
        OtTable ligature = set.follow16(2 + uint64_t(i) * 2);
        bool matches = ligature.uint16At(2) == count;
        for (uint32_t k = 1; matches && k < count; ++k)
            matches = ligature.uint16At(4 + uint64_t(k - 1) * 2) == glyphs[k];
        if (matches)
            return true;
    }
    return false;
}

bool applyContextual(OtApply* apply, const OtSubtable& subtable, uint32_t index) {
    const OtGlyphs& glyphs = apply->shape->glyphs;
    return useRules(subtable, glyphs.storage.data[glyphs.next].id, index,
        [&](const Rule& rule) { return apply->shape->budget > 0 && applyRule(apply, rule); });
}

} // namespace

void otApplySetLookup(OtApply* apply, const OtPlanLookup& lookup) {
    apply->lookup = lookup.lookup;
    apply->mask = lookup.mask;
    apply->syllables = lookup.isSyllabic ? 0xff : 0;
    apply->isRandom = lookup.isRandom;
    // Substitution matches the characters that control it, such as the selectors, unless its feature leaves them to the
    // shaper. Positioning passes over all of them.
    OtTraits joiner = lookup.skipsJoiner ? 0 : OtTrait_ZeroWidthJoiner;
    if (apply->layout == OtLayout_Positioning) {
        apply->inputTraits = joiner;
        apply->contextTraits = 0;
    } else {
        apply->inputTraits = OtTrait_Hidden | OtTrait_ZeroWidthNonJoiner | joiner;
        apply->contextTraits = OtTrait_Hidden | (lookup.skipsNonJoiner ? 0 : OtTrait_ZeroWidthNonJoiner);
    }
    apply->base = UINT32_MAX;
    apply->basesEnd = 0;
}

uint32_t otApplyNextStart(const OtApply* apply, const OtPlanLookup& lookup) {
    const OtShape* shape = apply->shape;
    const OtGlyph* data = shape->glyphs.storage.data;
    uint32_t end = shape->glyphs.end;
    bool matchesNeighbours = otMatchesNeighbours(apply->lookup->type);
    for (uint32_t at = shape->glyphs.next;; ++at) {
        if (shape->starts.isValid)
            at = otStartsNext(shape->starts, lookup.bit, at);
        if (at >= end)
            return end;
        const OtGlyph& glyph = data[at];
        if ((glyph.lookups & lookup.bit) == 0 || (glyph.mask & lookup.mask) == 0 || otApplyIgnores(apply, glyph))
            continue;
        if (!matchesNeighbours)
            return at;
        OtNeighbours neighbours = findNeighbours(apply, at);
        UnmatchedPlace place = unmatchedPlace(apply, neighbours, glyph.id);
        if (!neighbours.isCertain || *place.entry != place.key)
            return at;
    }
}

bool otApplyLookup(OtApply* apply) {
    OtLookup* lookup = apply->lookup;
    const OtGlyphs& glyphs = apply->shape->glyphs;
    uint16_t glyph = glyphs.storage.data[glyphs.next].id;
    bool matchesNeighbours = otMatchesNeighbours(lookup->type);
    UnmatchedPlace place{};
    if (matchesNeighbours) {
        apply->neighbours = findNeighbours(apply, glyphs.next);
        place = unmatchedPlace(apply, apply->neighbours, glyph);
        if (apply->neighbours.isCertain && *place.entry == place.key)
            return false;
    }
    OtApplyFn applyFn = apply->applyFn;
    if (matchesNeighbours && lookup->type != OtLookupType_Ligature)
        applyFn = applyContextual;
    OtLookupStart start = otLookupStart(lookup, glyph, 0);
    while (start.subtable < lookup->subtableCount) {
        if (applyFn(apply, lookup->subtables[start.subtable], start.index))
            return true;
        start = otLookupStart(lookup, glyph, start.subtable + 1u);
    }
    // A run that is out of budget has not tried every rule.
    if (matchesNeighbours && apply->neighbours.isCertain && !apply->neighbours.isMatched && apply->shape->budget > 0)
        *place.entry = place.key;
    return false;
}

bool otApplyFiltersMark(const OtApply* apply, const OtGlyph& glyph) {
    OtLookupFlags flags = apply->lookup->flags;
    if ((flags & OtLookupFlag_MarkFilteringSet) != 0)
        return !otCovers(apply->lookup->markSet, glyph.id);
    OtLookupFlags attachment = flags & OtLookupFlag_MarkAttachmentClass;
    return attachment != 0 && attachment != (glyph.flags & OtLookupFlag_MarkAttachmentClass);
}

bool otApplyMatchBefore(OtApply* apply, OtTable table, uint32_t at, uint32_t count) {
    return matchBefore(apply, Sequence{table.from(at), table, count, MatchKind_Coverage});
}

bool otApplyMatchAfter(OtApply* apply, OtTable table, uint32_t at, uint32_t count, uint32_t from) {
    return matchAfter(apply, Sequence{table.from(at), table, count, MatchKind_Coverage}, from);
}

bool otLookupWouldApply(const OtLookup* lookup, const uint16_t* glyphs, uint32_t count, bool isBare) {
    OtLookupStart start = otLookupFindStart(lookup, glyphs[0], 0);
    for (; start.subtable < lookup->subtableCount; start = otLookupFindStart(lookup, glyphs[0], start.subtable + 1u)) {
        const OtSubtable& subtable = lookup->subtables[start.subtable];
        bool applies = count == 1;
        if (subtable.type == OtLookupType_Ligature) {
            applies = hasLigature(subtable.table.follow16(6 + uint64_t(start.index) * 2), glyphs, count);
        } else if (subtable.type == OtLookupType_Context || subtable.type == OtLookupType_ChainedContext) {
            applies = useRules(subtable, glyphs[0], start.index, [&](const Rule& rule) {
                bool matches = rule.input.count + 1 == count;
                matches = matches && !(isBare && (rule.before.count != 0 || rule.after.count != 0));
                for (uint32_t k = 1; matches && k < count; ++k)
                    matches = rule.input.matches(k - 1, glyphs[k]);
                return matches;
            });
        }
        if (applies)
            return true;
    }
    return false;
}

} // namespace pr_impl
