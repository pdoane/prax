// Applying the lookups of GSUB (https://learn.microsoft.com/typography/opentype/spec/gsub).

#include "text/backends/builtin/src/ot_substitute.h"

#include "pr/mem.h"

#include "text/backends/builtin/src/ot_lookup.h"
#include "text/backends/builtin/src/ot_stretch.h"
#include "text/backends/builtin/src/ot_syllable.h"

namespace pr_impl {

namespace {

// How a substitution makes a glyph, which its flags record.
enum {
    Origin_Replaced,        // it takes the place of one glyph
    Origin_Ligated,         // or of several
    Origin_Multiplied,      // it is one of several that take the place of one
};
typedef uint8_t Origin;

// Changes the glyph to `id`. `fallback` is the class of the new glyph in a font that gives its glyphs no classes, or
// zero to keep that of the old one.
void setGlyph(OtApply* apply, OtGlyph& glyph, uint16_t id, Origin origin, OtGlyphFlags fallback) {
    OtShape* shape = apply->shape;
    const OtPlanGlyph& known = otPlanGlyph(shape->plan, shape->font, shape->face, id);
    OtGlyphFlags history = OtGlyphFlags((glyph.flags & OtGlyphFlag_History) | OtGlyphFlag_Substituted);
    if (origin == Origin_Ligated)
        history = OtGlyphFlags((history | OtGlyphFlag_Ligated) & ~OtGlyphFlag_Multiplied);
    else if (origin == Origin_Multiplied)
        history |= OtGlyphFlag_Multiplied;
    if (shape->face->glyphClasses.size != 0)
        glyph.flags = history | known.flags;
    else if (fallback != 0)
        glyph.flags = history | fallback;
    else
        glyph.flags = OtGlyphFlags(history | (glyph.flags & ~OtGlyphFlag_History));
    glyph.id = id;
    glyph.traits &= OtTraits(~OtTrait_Ignorable);
    glyph.lookups = known.lookups[OtLayout_Substitution];
    shape->lookups |= glyph.lookups;
    if (shape->starts.isValid)
        otStartsAdd(&shape->starts, uint32_t(&glyph - shape->glyphs.storage.data), glyph.lookups);
}

// Replaces the current glyph with one glyph.
void replaceCurrent(OtApply* apply, uint16_t id) {
    OtGlyphs& glyphs = apply->shape->glyphs;
    setGlyph(apply, glyphs.storage.data[glyphs.next], id, Origin_Replaced, 0);
    otGlyphsKeep(&glyphs, 1);
}

bool applySingle(OtApply* apply, const OtSubtable& subtable, uint32_t index, uint16_t id) {
    if (subtable.format == 1) {
        replaceCurrent(apply, uint16_t(id + subtable.table.uint16At(4)));
        return true;
    }
    if (subtable.format != 2 || index >= subtable.table.uint16At(4))
        return false;
    replaceCurrent(apply, subtable.table.uint16At(6 + uint64_t(index) * 2));
    return true;
}

bool applyMultiple(OtApply* apply, const OtSubtable& subtable, uint32_t index) {
    if (subtable.format != 1 || index >= subtable.table.uint16At(4))
        return false;
    OtShape* shape = apply->shape;
    OtGlyphs& glyphs = shape->glyphs;
    OtTable sequence = subtable.table.follow16(6 + uint64_t(index) * 2);
    uint32_t count = sequence.uint16At(0);
    if (count == 1) {
        replaceCurrent(apply, sequence.uint16At(2));
        return true;
    }
    // The specification forbids an empty sequence, but fonts have them to remove a glyph.
    if (count == 0) {
        shape->starts.isValid = false;
        otGlyphsDrop(&glyphs);
        return true;
    }
    if (glyphs.done + glyphs.remaining() + count > shape->maxGlyphs) {
        shape->budget = 0;
        return false;
    }
    OtGlyph source = glyphs.storage.data[glyphs.next];
    // The pieces of a ligature are ligatures no longer.
    OtGlyphFlags fallback = (source.flags & OtGlyphFlag_Ligature) != 0 ? OtGlyphFlag_Base : 0;
    // The current glyph is input until its pieces are written, so the first piece may take its place.
    shape->starts.isValid = false;
    ++glyphs.next;
    otGlyphsReserve(&glyphs, count);
    for (uint32_t i = 0; i < count; ++i) {
        OtGlyph piece = source;
        if (otLigatureNumber(source) == 0)
            piece.ligature = uint8_t(i & 0xf);
        setGlyph(apply, piece, sequence.uint16At(2 + uint64_t(i) * 2), Origin_Multiplied, fallback);
        glyphs.storage.data[glyphs.done++] = piece;
    }
    return true;
}

bool applyAlternate(OtApply* apply, const OtSubtable& subtable, uint32_t index) {
    if (subtable.format != 1 || index >= subtable.table.uint16At(4))
        return false;
    const OtGlyphs& glyphs = apply->shape->glyphs;
    OtTable alternates = subtable.table.follow16(6 + uint64_t(index) * 2);
    uint32_t count = alternates.uint16At(0);
    // The value of the feature for the glyph, in the bits of the feature, chooses the alternate.
    uint32_t lowest = apply->mask & (0u - apply->mask);
    uint32_t value = lowest != 0 ? (glyphs.storage.data[glyphs.next].mask & apply->mask) / lowest : 0;
    if (apply->isRandom && count != 0 && value == apply->mask / (lowest != 0 ? lowest : 1)) {
        // The generator is HarfBuzz's, product and all, so that text looks the same shaped by either.
        apply->shape->random = apply->shape->random * 48271 % 2147483647;
        value = apply->shape->random % count + 1;
    }
    if (value == 0 || value > count)
        return false;
    replaceCurrent(apply, alternates.uint16At(2 + uint64_t(value - 1) * 2));
    return true;
}

// Returns the ligature field of a mark on component `component` of ligature `number`.
uint8_t ligatureOf(uint32_t number, uint32_t component) {
    return uint8_t(number << 5 | (component & 0xf));
}

// Replaces the `count` matched glyphs with the ligature `id`. The glyphs between them, which the lookup ignored, stay
// after it, and are marks on the components that they followed.
void ligate(OtApply* apply, uint32_t count, uint16_t id) {
    OtShape* shape = apply->shape;
    OtGlyphs& glyphs = shape->glyphs;
    OtGlyph* data = glyphs.storage.data;
    const uint32_t* matches = apply->matches;
    otGlyphsMergeInput(&glyphs, matches[0], matches[count - 1] + 1);

    // A base with marks is still a base, which later marks attach to. A ligature of marks only is a mark, and stays on
    // the component that its first mark is on.
    OtGlyph& first = data[glyphs.next];
    bool followedByMarks = true;
    for (uint32_t i = 1; i < count; ++i)
        followedByMarks = followedByMarks && otIsMark(data[matches[i]]);
    bool isMark = followedByMarks && otIsMark(first);
    bool isLigature = !isMark && !(followedByMarks && (first.flags & OtGlyphFlag_Base) != 0);
    uint32_t number = 0;
    if (isLigature) {
        shape->ligatureCount += (shape->ligatureCount + 1) % 8 == 0 ? 2 : 1;
        number = shape->ligatureCount % 8;
    }

    // The component of the new ligature that a mark is on, given the one that it is on in the glyph that it follows:
    // the components of the glyphs before that glyph come first.
    uint32_t lastNumber = otLigatureNumber(first);
    uint32_t lastCount = otLigatureCount(first);
    uint32_t total = lastCount;
    auto moved = [&](const OtGlyph& mark) {
        uint32_t component = otLigatureComponent(mark);
        if (component == 0 || component > lastCount)
            component = lastCount;
        return ligatureOf(number, total - lastCount + component);
    };
    if (isLigature)
        first.ligature = uint8_t(number << 5 | kOtLigatureSelf | (apply->componentCount & 0xf));
    setGlyph(apply, first, id, Origin_Ligated, isLigature ? OtGlyphFlag_Ligature : 0);
    shape->starts.isValid = false;
    otGlyphsKeep(&glyphs, 1);
    for (uint32_t i = 1; i < count; ++i) {
        for (uint32_t k = glyphs.next; isLigature && k < matches[i]; ++k)
            data[k].ligature = moved(data[k]);
        otGlyphsKeep(&glyphs, matches[i] - glyphs.next);
        const OtGlyph& component = data[glyphs.next];
        lastNumber = otLigatureNumber(component);
        lastCount = otLigatureAdded(component);
        total += lastCount;
        ++glyphs.next;
    }
    // The marks that follow the last glyph, if they are on it as a ligature, are now on the new one.
    for (uint32_t i = glyphs.next; !isMark && lastNumber != 0 && i < glyphs.end; ++i) {
        if (otLigatureNumber(data[i]) != lastNumber || otLigatureComponent(data[i]) == 0)
            break;
        data[i].ligature = moved(data[i]);
    }
}

bool applyLigature(OtApply* apply, const OtSubtable& subtable, uint32_t index) {
    if (subtable.format != 1 || index >= subtable.table.uint16At(4))
        return false;
    OtTable set = subtable.table.follow16(6 + uint64_t(index) * 2);
    uint32_t setCount = set.uint16At(0);
    // Most ligatures fail at the second glyph.
    OtNeighbours& neighbours = apply->neighbours;
    for (uint32_t i = 0; i < setCount; ++i) {
        OtTable ligature = set.follow16(2 + uint64_t(i) * 2);
        uint32_t count = ligature.uint16At(2);
        if (count == 0 || (count > 1 && neighbours.isCertain && ligature.uint16At(4) != neighbours.after))
            continue;
        neighbours.isMatched = true;
        if (count == 1) {
            replaceCurrent(apply, ligature.uint16At(0));
            return true;
        }
        bool matched = otApplyMatchInput(apply, count, [&](uint32_t k, const OtGlyph& glyph) {
            return glyph.id == ligature.uint16At(4 + uint64_t(k - 1) * 2);
        });
        if (!matched)
            continue;
        ligate(apply, count, ligature.uint16At(0));
        return true;
    }
    return false;
}

// Replaces the current glyph in place, by its context. It does not move past the glyph, because the lookup runs
// backward over the glyphs.
bool applyReverseChain(OtApply* apply, const OtSubtable& subtable, uint32_t index) {
    // Another lookup cannot apply this type, whose order through the glyphs is its own.
    if (subtable.format != 1 || apply->nesting != 0)
        return false;
    OtTable table = subtable.table;
    uint32_t beforeCount = table.uint16At(4);
    uint32_t after = 6 + beforeCount * 2;
    uint32_t afterCount = table.uint16At(after);
    uint32_t substitutes = after + 2 + afterCount * 2;
    if (index >= table.uint16At(substitutes))
        return false;
    OtGlyphs& glyphs = apply->shape->glyphs;
    if (!otApplyMatchBefore(apply, table, 6, beforeCount) ||
            !otApplyMatchAfter(apply, table, after + 2, afterCount, glyphs.next + 1))
        return false;
    uint16_t id = table.uint16At(substitutes + 2 + uint64_t(index) * 2);
    setGlyph(apply, glyphs.storage.data[glyphs.next], id, Origin_Replaced, 0);
    return true;
}

bool applySubstitution(OtApply* apply, const OtSubtable& subtable, uint32_t index) {
    const OtGlyphs& glyphs = apply->shape->glyphs;
    uint16_t id = glyphs.storage.data[glyphs.next].id;
    switch (subtable.type) {
        case OtLookupType_Single:
            return applySingle(apply, subtable, index, id);
        case OtLookupType_Multiple:
            return applyMultiple(apply, subtable, index);
        case OtLookupType_Alternate:
            return applyAlternate(apply, subtable, index);
        case OtLookupType_Ligature:
            return applyLigature(apply, subtable, index);
        case OtLookupType_ReverseChain:
            return applyReverseChain(apply, subtable, index);
        default:
            return false;
    }
}

// Applies the lookups [first, end) of the plan, each over the whole run before the next.
void applyLookups(OtApply* apply, uint32_t first, uint32_t end) {
    OtShape* shape = apply->shape;
    OtGlyphs& glyphs = shape->glyphs;
    // A lookup may make glyphs that those after it start at.
    for (uint32_t k = otNextLookup(shape->lookups, first); k < end && shape->budget > 0;
            k = otNextLookup(shape->lookups, k + 1)) {
        const OtPlanLookup& lookup = shape->plan->lookups[OtLayout_Substitution].data[k];
        otApplySetLookup(apply, lookup);
        if (lookup.lookup->type == OtLookupType_ReverseChain) {
            for (uint32_t i = glyphs.end; i-- > 0;) {
                const OtGlyph& glyph = glyphs.storage.data[i];
                if ((glyph.lookups & lookup.bit) == 0 || (glyph.mask & lookup.mask) == 0 || otApplyIgnores(apply, glyph))
                    continue;
                glyphs.done = i;
                glyphs.next = i;
                otApplyLookup(apply);
            }
            continue;
        }
        otGlyphsBegin(&glyphs);
        if (!shape->starts.isValid && glyphs.end >= kOtStartsMin)
            otStartsOpen(&shape->starts, glyphs.storage.data, glyphs.end, UINT64_MAX);
        while (shape->budget > 0) {
            uint32_t at = otApplyNextStart(apply, lookup);
            otGlyphsKeep(&glyphs, at - glyphs.next);
            if (at == glyphs.end)
                break;
            --shape->budget;
            if (!otApplyLookup(apply))
                otGlyphsKeep(&glyphs, 1);
        }
        otGlyphsFinish(&glyphs);
    }
    otGlyphsBegin(&glyphs);
}

} // namespace

void otShapeSubstitute(OtShape* shape) {
    const OtPlan* plan = shape->plan;
    shape->starts.isValid = false;
    OtApply apply;
    apply.shape = shape;
    apply.applyFn = applySubstitution;
    apply.layout = OtLayout_Substitution;
    apply.nesting = 0;
    uint32_t next = 0;
    for (const OtPlanPause& pause : plan->pauses) {
        applyLookups(&apply, next, pause.lookup);
        next = pause.lookup;
        if (pause.kind == OtPause_Stretch)
            otStretchFind(shape);
        else
            otSyllablesPause(shape, pause.kind);
    }
    applyLookups(&apply, next, plan->lookups[OtLayout_Substitution].count);
}

} // namespace pr_impl
