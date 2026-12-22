// Applying the lookups of GPOS (https://learn.microsoft.com/typography/opentype/spec/gpos), or the pairs of the kern
// table, to the advances of the glyphs.

#include "text/backends/builtin/src/ot_position.h"

#include "pr/alloc.h"
#include "pr/float.h"
#include "pr/search.h"

#include "text/backends/builtin/src/aat_kern.h"
#include "text/backends/builtin/src/ot_lookup.h"
#include "text/backends/builtin/src/ot_mark.h"
#include "text/backends/builtin/src/ot_stretch.h"

namespace pr_impl {

namespace {

// The deepest that attached glyphs follow others.
constexpr uint32_t kMaxAttachments = 64;

// A point of a glyph that attaches to a point of another.
struct Anchor {
    int32_t x;
    int32_t y;
};

OtPosition& currentPosition(OtApply* apply) {
    return apply->shape->positions.data[apply->shape->glyphs.next];
}

// Makes the glyph `at` the current one.
void moveTo(OtApply* apply, uint32_t at) {
    apply->shape->glyphs.done = at;
    apply->shape->glyphs.next = at;
}

// Returns the number of bytes of a value record of `format`.
uint32_t valueSize(OtValueFormat format) {
    uint32_t size = 0;
    for (uint32_t bits = format & 0xff; bits != 0; bits &= bits - 1)
        size += 2;
    return size;
}

// Adds the value record at byte `at` of `table`, whose device tables are at offsets from the start of the table.
void addValue(const OtApply* apply, OtTable table, uint64_t at, OtValueFormat format, OtPosition* position) {
    const OtShape* shape = apply->shape;
    // An advance changes only along the line. The vertical advance grows down the line, against the axis.
    int32_t ignored = 0;
    int32_t yAdvance = 0;
    int32_t* fields[4] = {
        &position->xOffset,
        &position->yOffset,
        shape->isVertical ? &ignored : &position->xAdvance,
        shape->isVertical ? &yAdvance : &ignored,
    };
    for (uint32_t i = 0; i < 8; ++i) {
        if ((format >> i & 1) == 0)
            continue;
        if (i < 4)
            *fields[i] += table.int16At(at);
        else
            *fields[i - 4] += otFontDelta(shape->font, shape->face, table.follow16(at));
        at += 2;
    }
    position->yAdvance -= yAdvance;
}

Anchor readAnchor(const OtApply* apply, OtTable table) {
    Anchor anchor{table.int16At(2), table.int16At(4)};
    // The point that format 2 adds is for hinted outlines, which text placed in ems does not have.
    if (table.uint16At(0) == 3) {
        anchor.x += otFontDelta(apply->shape->font, apply->shape->face, table.follow16(6));
        anchor.y += otFontDelta(apply->shape->font, apply->shape->face, table.follow16(8));
    }
    return anchor;
}

// ---------------------------------------------------------------------------------------------------------------------
// Adjustments

bool applyAdjustment(OtApply* apply, const OtSubtable& subtable, uint32_t index) {
    OtTable table = subtable.table;
    OtValueFormat format = table.uint16At(4);
    uint64_t at = 6;
    if (subtable.format == 2) {
        if (index >= table.uint16At(6))
            return false;
        at = 8 + uint64_t(index) * valueSize(format);
    } else if (subtable.format != 1) {
        return false;
    }
    addValue(apply, table, at, format, &currentPosition(apply));
    moveTo(apply, apply->shape->glyphs.next + 1);
    return true;
}

// The value records of a pair.
struct PairRecord {
    OtTable table;              // the table that their device tables are at offsets from
    uint64_t at;                // the first record, which the second follows
    OtValueFormat formats[2];
};

// Finds the values of a pair of glyphs, the first of which has the coverage index `index`. Returns false if the
// subtable has none.
bool findPair(const OtSubtable& subtable, uint32_t index, uint16_t first, uint16_t second, PairRecord* out) {
    OtTable table = subtable.table;
    out->formats[0] = table.uint16At(4);
    out->formats[1] = table.uint16At(6);
    uint32_t size = valueSize(out->formats[0]) + valueSize(out->formats[1]);
    if (subtable.format == 1) {
        if (index >= table.uint16At(8))
            return false;
        // The second glyphs of the pairs, sorted, each with its values.
        OtTable set = table.follow16(10 + uint64_t(index) * 2);
        uint32_t stride = size + 2;
        uint32_t count = set.recordsAt(2, set.uint16At(0), stride);
        uint32_t at = partitionPoint(0, count, [&](uint32_t i) { return set.uint16At(2 + uint64_t(i) * stride) < second; });
        out->table = set;
        out->at = 4 + uint64_t(at) * stride;
        return at != count && set.uint16At(out->at - 2) == second;
    }
    if (subtable.format != 2)
        return false;
    uint32_t firstClass = otClass(table.follow16(8), first);
    uint32_t secondClass = otClass(table.follow16(10), second);
    uint32_t secondCount = table.uint16At(14);
    if (firstClass >= table.uint16At(12) || secondClass >= secondCount)
        return false;
    out->table = table;
    out->at = 16 + (uint64_t(firstClass) * secondCount + secondClass) * size;
    return true;
}

bool applyPair(OtApply* apply, const OtSubtable& subtable, uint32_t index) {
    const OtGlyphs& glyphs = apply->shape->glyphs;
    uint32_t second = glyphs.next;
    if (!otApplyNext(apply, &second))
        return false;
    PairRecord record;
    if (!findPair(subtable, index, glyphs.storage.data[glyphs.next].id, glyphs.storage.data[second].id, &record))
        return false;
    OtPosition* positions = apply->shape->positions.data;
    addValue(apply, record.table, record.at, record.formats[0], &positions[glyphs.next]);
    addValue(apply, record.table, record.at + valueSize(record.formats[0]), record.formats[1], &positions[second]);
    // The second glyph may be the first of the next pair, unless this pair adjusted it.
    moveTo(apply, record.formats[1] != 0 ? second + 1 : second);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Attachments

// Unlinks a glyph from the one that it is cursively attached to, and turns the links of the chain that it leads to
// around, so that they lead to the glyph.
void reverseCursive(OtShape* shape, uint32_t glyph, uint32_t newParent) {
    OtPosition* positions = shape->positions.data;
    uint32_t at = glyph;
    OtPosition& first = positions[at];
    int32_t parent = first.attachment == OtAttachment_Cursive ? first.parent : 0;
    int32_t across = shape->isVertical ? first.xOffset : first.yOffset;
    if (parent != 0)
        first.parent = 0;
    // Each step has the link of the glyph `at` as it was, and gives it to the parent in reverse.
    for (uint32_t depth = 0; parent != 0 && depth < kMaxAttachments; ++depth) {
        uint32_t next = uint32_t(int32_t(at) + parent);
        if (next == newParent)
            return;
        OtPosition& position = positions[next];
        int32_t nextParent = position.attachment == OtAttachment_Cursive ? position.parent : 0;
        int32_t nextAcross = shape->isVertical ? position.xOffset : position.yOffset;
        position.parent = -parent;
        position.attachment = OtAttachment_Cursive;
        (shape->isVertical ? position.xOffset : position.yOffset) = -across;
        at = next;
        parent = nextParent;
        across = nextAcross;
    }
}

// Joins the exit of the glyph before to the entry of the current one.
bool applyCursive(OtApply* apply, const OtSubtable& subtable, uint32_t index) {
    OtShape* shape = apply->shape;
    const OtGlyph* data = shape->glyphs.storage.data;
    uint32_t current = shape->glyphs.next;
    if (subtable.format != 1 || index >= subtable.table.uint16At(4))
        return false;
    OtTable entry = subtable.table.follow16(6 + uint64_t(index) * 4);
    if (entry.size == 0)
        return false;
    uint32_t before = current;
    do {
        if (before-- == 0)
            return false;
    } while (otApplyIgnores(apply, data[before]) || otPassesOver(data[before], apply->inputTraits));
    if ((data[before].mask & apply->mask) == 0)
        return false;
    uint32_t beforeIndex = otCoverageIndex(subtable.coverage, data[before].id);
    if (beforeIndex >= subtable.table.uint16At(4))
        return false;
    OtTable exit = subtable.table.follow16(6 + uint64_t(beforeIndex) * 4 + 2);
    if (exit.size == 0)
        return false;
    Anchor from = readAnchor(apply, exit);
    Anchor to = readAnchor(apply, entry);

    // Along the line, the advance of the first glyph on it ends at the anchor, and the second starts there.
    OtPosition* positions = shape->positions.data;
    OtPosition& a = positions[before];
    OtPosition& b = positions[current];
    if (shape->isVertical) {
        a.yAdvance = from.y + a.yOffset;
        int32_t shift = to.y + b.yOffset;
        b.yAdvance -= shift;
        b.yOffset -= shift;
    } else if (shape->direction == PrTextDirection_Ltr) {
        a.xAdvance = from.x + a.xOffset;
        int32_t shift = to.x + b.xOffset;
        b.xAdvance -= shift;
        b.xOffset -= shift;
    } else {
        int32_t shift = from.x + a.xOffset;
        a.xAdvance -= shift;
        a.xOffset -= shift;
        b.xAdvance = to.x + b.xOffset;
    }

    // Across the line, one of the two follows the other: the lookup says which end of the chain keeps to the baseline.
    bool lastStays = (apply->lookup->flags & OtLookupFlag_RightToLeft) != 0;
    uint32_t child = lastStays ? before : current;
    uint32_t parent = lastStays ? current : before;
    int32_t across = shape->isVertical ? to.x - from.x : to.y - from.y;
    if (!lastStays)
        across = -across;
    reverseCursive(shape, child, parent);
    positions[child].parent = int32_t(parent) - int32_t(child);
    positions[child].attachment = OtAttachment_Cursive;
    (shape->isVertical ? positions[child].xOffset : positions[child].yOffset) = across;
    // Two glyphs that follow each other would have no baseline.
    if (positions[parent].parent == -positions[child].parent) {
        positions[parent].parent = 0;
        (shape->isVertical ? positions[parent].xOffset : positions[parent].yOffset) = 0;
    }
    shape->hasAttachments = true;
    moveTo(apply, current + 1);
    return true;
}

// Returns true if the glyph `at` is a piece, but not the first, of a glyph that a substitution split. A mark attaches
// to the first piece, or to a mark among the pieces.
bool isLaterPiece(const OtGlyph* data, uint32_t at) {
    const OtGlyph& glyph = data[at];
    if ((glyph.flags & OtGlyphFlag_Multiplied) == 0 || otLigatureComponent(glyph) == 0 || at == 0)
        return false;
    const OtGlyph& before = data[at - 1];
    return !otIsMark(before) && (before.flags & OtGlyphFlag_Multiplied) != 0 &&
        otLigatureNumber(before) == otLigatureNumber(glyph) &&
        otLigatureComponent(before) + 1 == otLigatureComponent(glyph);
}

// Finds the glyph before the current one that marks attach to: the nearest that is not a mark, and that is the first of
// its pieces or that the subtable covers. The first piece may since have joined a ligature, which takes the marks of
// the others if `isLigature`. Returns UINT32_MAX for none.
uint32_t findBase(OtApply* apply, OtTable coverage, bool isLigature) {
    const OtGlyphs& glyphs = apply->shape->glyphs;
    const OtGlyph* data = glyphs.storage.data;
    if (apply->basesEnd > glyphs.next) {
        apply->basesEnd = 0;
        apply->base = UINT32_MAX;
    }
    for (uint32_t i = glyphs.next; i > apply->basesEnd; --i) {
        const OtGlyph& glyph = data[i - 1];
        if (otIsMark(glyph) || otPassesOver(glyph, apply->inputTraits) || (glyph.mask & apply->mask) == 0)
            continue;
        bool isPiece = isLaterPiece(data, i - 1);
        if (isLigature)
            isPiece = (glyph.flags & OtGlyphFlag_Multiplied) != 0 && otLigatureComponent(glyph) != 0;
        if (isPiece && !otCovers(coverage, glyph.id))
            continue;
        apply->base = i - 1;
        break;
    }
    apply->basesEnd = glyphs.next;
    return apply->base;
}

// Attaches the current mark, whose coverage index is `index`, to the glyph `base`, whose anchors are the row `row` of
// `anchors`, a matrix by row and class of mark. Returns false if the row has no anchor for the mark's class.
bool attachMark(OtApply* apply, OtTable marks, uint32_t index, uint32_t base, OtTable anchors, uint32_t row,
        uint32_t classCount) {
    if (index >= marks.uint16At(0) || row >= anchors.uint16At(0))
        return false;
    uint32_t markClass = marks.uint16At(2 + uint64_t(index) * 4);
    if (markClass >= classCount)
        return false;
    OtTable baseAnchor = anchors.follow16(2 + (uint64_t(row) * classCount + markClass) * 2);
    if (baseAnchor.size == 0)
        return false;
    Anchor markPoint = readAnchor(apply, marks.follow16(2 + uint64_t(index) * 4 + 2));
    Anchor basePoint = readAnchor(apply, baseAnchor);

    OtShape* shape = apply->shape;
    OtPosition* positions = shape->positions.data;
    uint32_t current = shape->glyphs.next;
    OtPosition& mark = positions[current];
    mark.parent = int32_t(base) - int32_t(current);
    mark.attachment = OtAttachment_Mark;
    mark.xOffset = basePoint.x - markPoint.x;
    mark.yOffset = basePoint.y - markPoint.y;
    // Across the line, the mark moves with its base, and with what the base is joined to.
    uint32_t at = base;
    for (uint32_t depth = 0; depth < kMaxAttachments; ++depth) {
        if (shape->isVertical)
            mark.xOffset += positions[at].xOffset;
        else
            mark.yOffset += positions[at].yOffset;
        if (positions[at].attachment != OtAttachment_Cursive || positions[at].parent == 0)
            break;
        at = uint32_t(int32_t(at) + positions[at].parent);
    }
    shape->hasAttachments = true;
    moveTo(apply, current + 1);
    return true;
}

bool applyMarkToBase(OtApply* apply, const OtSubtable& subtable, uint32_t index) {
    OtTable table = subtable.table;
    OtTable coverage = table.follow16(4);
    uint32_t base = findBase(apply, coverage, false);
    if (base == UINT32_MAX)
        return false;
    uint32_t row = otCoverageIndex(coverage, apply->shape->glyphs.storage.data[base].id);
    if (row == kOtCoverageMissing)
        return false;
    return attachMark(apply, table.follow16(8), index, base, table.follow16(10), row, table.uint16At(6));
}

bool applyMarkToLigature(OtApply* apply, const OtSubtable& subtable, uint32_t index) {
    const OtGlyphs& glyphs = apply->shape->glyphs;
    const OtGlyph* data = glyphs.storage.data;
    OtTable table = subtable.table;
    OtTable coverage = table.follow16(4);
    uint32_t base = findBase(apply, coverage, true);
    if (base == UINT32_MAX)
        return false;
    uint32_t ligature = otCoverageIndex(coverage, data[base].id);
    OtTable ligatures = table.follow16(10);
    if (ligature == kOtCoverageMissing || ligature >= ligatures.uint16At(0))
        return false;
    OtTable components = ligatures.follow16(2 + uint64_t(ligature) * 2);
    uint32_t count = components.uint16At(0);
    if (count == 0)
        return false;
    // A mark that was not on a component as the ligature formed is on the last.
    uint32_t component = otLigatureComponent(data[glyphs.next]);
    uint32_t number = otLigatureNumber(data[base]);
    if (number == 0 || number != otLigatureNumber(data[glyphs.next]) || component == 0 || component > count)
        component = count;
    return attachMark(apply, table.follow16(8), index, base, components, component - 1, table.uint16At(6));
}

bool applyMarkToMark(OtApply* apply, const OtSubtable& subtable, uint32_t index) {
    const OtGlyphs& glyphs = apply->shape->glyphs;
    const OtGlyph* data = glyphs.storage.data;
    // The mark before is the one next to this, whatever the lookup ignores, as long as it is of the marks that the
    // lookup sees.
    constexpr OtLookupFlags kFilters = OtLookupFlag_MarkFilteringSet | OtLookupFlag_MarkAttachmentClass;
    bool isFiltered = (apply->lookup->flags & kFilters) != 0;
    uint32_t before = glyphs.next;
    do {
        if (before-- == 0)
            return false;
    } while ((isFiltered && otIsMark(data[before]) && otApplyFiltersMark(apply, data[before])) ||
        otPassesOver(data[before], apply->inputTraits));
    if (!otIsMark(data[before]) || (data[before].mask & apply->mask) == 0)
        return false;
    // Two marks attach if they are on the same base, or on the same component of a ligature, or if either is itself a
    // ligature.
    const OtGlyph& a = data[glyphs.next];
    const OtGlyph& b = data[before];
    bool attaches = false;
    if (otLigatureNumber(a) == otLigatureNumber(b)) {
        attaches = otLigatureNumber(a) == 0 || otLigatureComponent(a) == otLigatureComponent(b);
    } else {
        attaches = (otLigatureNumber(a) != 0 && otLigatureComponent(a) == 0) ||
            (otLigatureNumber(b) != 0 && otLigatureComponent(b) == 0);
    }
    if (!attaches)
        return false;
    OtTable table = subtable.table;
    uint32_t row = otCoverageIndex(table.follow16(4), b.id);
    if (row == kOtCoverageMissing)
        return false;
    return attachMark(apply, table.follow16(8), index, before, table.follow16(10), row, table.uint16At(6));
}

bool applyPositioning(OtApply* apply, const OtSubtable& subtable, uint32_t index) {
    switch (subtable.type) {
        case OtLookupType_Adjustment:
            return applyAdjustment(apply, subtable, index);
        case OtLookupType_Pair:
            return applyPair(apply, subtable, index);
        case OtLookupType_Cursive:
            return applyCursive(apply, subtable, index);
        case OtLookupType_MarkToBase:
            return subtable.format == 1 && applyMarkToBase(apply, subtable, index);
        case OtLookupType_MarkToLigature:
            return subtable.format == 1 && applyMarkToLigature(apply, subtable, index);
        case OtLookupType_MarkToMark:
            return subtable.format == 1 && applyMarkToMark(apply, subtable, index);
        default:
            return false;
    }
}

// Adds to the position of each attached glyph the position of the glyph that it is attached to, and takes from a mark's
// the advances between the two.
void resolveAttachment(OtShape* shape, uint32_t glyph, uint32_t depth) {
    OtPosition* positions = shape->positions.data;
    OtPosition& position = positions[glyph];
    int32_t parent = position.parent;
    if (parent == 0)
        return;
    position.parent = 0;
    uint32_t base = uint32_t(int32_t(glyph) + parent);
    if (depth == 0)
        return;
    resolveAttachment(shape, base, depth - 1);
    if (position.attachment == OtAttachment_Cursive) {
        if (shape->isVertical)
            position.xOffset += positions[base].xOffset;
        else
            position.yOffset += positions[base].yOffset;
        return;
    }
    if (shape->isVertical)
        position.yOffset += positions[base].yOffset;
    else
        position.xOffset += positions[base].xOffset;
    // A mark follows its base in the text. The pen is past the base's advance when it comes to the mark, or, right to
    // left, past the mark's when it comes to the base.
    bool isForward = shape->isVertical || shape->direction == PrTextDirection_Ltr;
    int32_t sign = isForward ? -1 : 1;
    for (uint32_t k = isForward ? base : base + 1; k < (isForward ? glyph : glyph + 1); ++k) {
        position.xOffset += sign * positions[k].xAdvance;
        position.yOffset += sign * positions[k].yAdvance;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Kerning

// Returns what the current lookup, which only kerns, does to two glyphs.
OtPairValue readKerning(const OtApply* apply, uint16_t first, uint16_t second) {
    OtPairValue out{.pair = uint32_t(first) << 16 | second};
    const OtLookup* lookup = apply->lookup;
    for (uint32_t i = 0; i < lookup->subtableCount; ++i) {
        const OtSubtable& subtable = lookup->subtables[i];
        uint32_t index = otCoverageIndex(subtable.coverage, first);
        PairRecord record;
        if (index == kOtCoverageMissing || !findPair(subtable, index, first, second, &record))
            continue;
        OtPosition change{};
        addValue(apply, record.table, record.at, record.formats[0], &change);
        out.advance = change.xAdvance;
        out.offset = change.xOffset;
        out.isFound = 1;
        break;
    }
    return out;
}

// Applies a lookup of plain pairs to a horizontal run, as applyPair does.
void applyKerning(OtApply* apply, OtPlanLookup& lookup) {
    OtShape* shape = apply->shape;
    const OtGlyph* data = shape->glyphs.storage.data;
    OtPosition* positions = shape->positions.data;
    OtPairCache* pairs = otPairCache(&lookup.pairs);
    auto read = [&](uint16_t first, uint16_t second) { return readKerning(apply, first, second); };
    uint32_t count = shape->glyphs.end;
    // The lookup sees every glyph of most runs, and then each pair is of neighbors.
    constexpr OtLookupFlags kFilters = OtLookupFlag_MarkFilteringSet | OtLookupFlag_MarkAttachmentClass;
    OtLookupFlags flags = lookup.lookup->flags;
    bool isFiltered = (flags & kFilters) != 0 && (shape->flags & OtGlyphFlag_Mark) != 0;
    if (!isFiltered && (shape->flags & flags & OtLookupFlag_IgnoreAll) == 0 && (shape->traits & OtTrait_Ignorable) == 0) {
        for (uint32_t i = 1; i < count; ++i) {
            if ((data[i - 1].lookups & lookup.bit) == 0 || (data[i - 1].mask & lookup.mask) == 0 ||
                    (data[i].mask & lookup.mask) == 0)
                continue;
            OtPairValue value = otPairFind(pairs, data[i - 1].id, data[i].id, read);
            positions[i - 1].xAdvance += value.advance;
            positions[i - 1].xOffset += value.offset;
        }
        return;
    }
    for (uint32_t i = 0; i < count;) {
        const OtGlyph& glyph = data[i];
        uint32_t second = i;
        if ((glyph.lookups & lookup.bit) == 0 || (glyph.mask & lookup.mask) == 0 || otApplyIgnores(apply, glyph) ||
                !otApplyNext(apply, &second)) {
            ++i;
            continue;
        }
        OtPairValue value = otPairFind(pairs, glyph.id, data[second].id, read);
        positions[i].xAdvance += value.advance;
        positions[i].xOffset += value.offset;
        i = value.isFound != 0 ? second : i + 1;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Widths

// Gives a space that the font has no glyph for the width that its character names.
void widenSpace(OtShape* shape, const OtGlyph& glyph, OtPosition* position) {
    int32_t em = int32_t(shape->face->unitsPerEm);
    int32_t width = 0;
    uint16_t like = 0;                  // the glyph whose width the space has, or zero
    auto fraction = [&](int32_t divisor) { return (em + divisor / 2) / divisor; };
    switch (glyph.codePoint) {
        case 0x2000:
        case 0x2002:
            width = fraction(2);
            break;
        case 0x2001:
        case 0x2003:
        case 0x3000:
            width = em;
            break;
        case 0x2004:
            width = fraction(3);
            break;
        case 0x2005:
            width = fraction(4);
            break;
        case 0x2006:
            width = fraction(6);
            break;
        case 0x2007:
            for (uint32_t digit = '0'; digit <= '9' && like == 0; ++digit)
                like = otFaceGlyph(shape->face, digit);
            break;
        case 0x2008:
            like = otFaceGlyph(shape->face, '.');
            if (like == 0)
                like = otFaceGlyph(shape->face, ',');
            break;
        case 0x2009:
            width = fraction(5);
            break;
        case 0x200a:
            width = fraction(16);
            break;
        case 0x202f:
            // Half of a space, which is between the widths that fonts give it.
            width = (shape->isVertical ? -position->yAdvance : position->xAdvance) / 2;
            break;
        case 0x205f:
            width = int32_t(int64_t(em) * 4 / 18);
            break;
        default:
            return;
    }
    if (like != 0)
        width = otPlanGlyph(shape->plan, shape->font, shape->face, like).advance;
    if (width == 0)
        return;
    if (shape->isVertical)
        position->yAdvance = -width;
    else
        position->xAdvance = width;
}

// Returns true if a mark that loses its advance is drawn over the glyph before it. Right to left, it is so without
// being moved.
bool marksHang(const OtShape* shape) {
    return shape->plan->hangsMarks && (shape->isVertical || shape->direction == PrTextDirection_Ltr);
}

// Takes the advance from a mark, which takes no space of its own.
void removeAdvance(OtPosition* position, bool hangs) {
    if (hangs) {
        position->xOffset -= position->xAdvance;
        position->yOffset -= position->yAdvance;
    }
    position->xAdvance = 0;
    position->yAdvance = 0;
}

// Sets the position of each glyph to its advance, and its lookups to those of GPOS.
void placeGlyphs(OtShape* shape) {
    uint32_t count = shape->glyphs.end;
    shape->positions.resize(count);
    OtGlyph* data = shape->glyphs.storage.data;
    bool hangs = marksHang(shape);
    bool losesMarks = shape->plan->losesMarks && shape->plan->losesMarksFirst;
    uint64_t lookups = 0;
    OtGlyphFlags flags = 0;
    for (uint32_t i = 0; i < count; ++i) {
        OtGlyph& glyph = data[i];
        flags |= glyph.flags;
        const OtPlanGlyph& known = otPlanGlyph(shape->plan, shape->font, shape->face, glyph.id);
        glyph.lookups = known.lookups[OtLayout_Positioning];
        lookups |= glyph.lookups;
        OtPosition position{};
        if (shape->isVertical) {
            // An upright glyph hangs from its vertical origin.
            PrVec2 origin = prFontGlyphVerticalOrigin(shape->font->font, glyph.id);
            position.yAdvance = -known.advance;
            position.xOffset = -int32_t(prF32Floor(origin.x * shape->font->advanceScale));
            position.yOffset = int32_t(prF32Round(origin.y * shape->font->advanceScale));
        } else {
            position.xAdvance = known.advance;
        }
        // The lookups for these scripts are made for marks that take no space. Those for others may widen a mark, which
        // then loses its advance.
        if (losesMarks && otIsMark(glyph))
            removeAdvance(&position, hangs);
        shape->positions.data[i] = position;
    }
    shape->lookups = lookups;
    shape->flags = flags;
    for (uint32_t i = 0; (shape->traits & OtTrait_SpaceFallback) != 0 && i < count; ++i) {
        if ((data[i].traits & OtTrait_SpaceFallback) != 0 && (data[i].flags & OtGlyphFlag_Ligated) == 0)
            widenSpace(shape, data[i], &shape->positions.data[i]);
    }
}

// Drops the glyphs that morx deleted, with their positions.
void dropDeleted(OtShape* shape) {
    OtGlyphs& glyphs = shape->glyphs;
    otGlyphsBegin(&glyphs);
    while (glyphs.next < glyphs.end) {
        if (glyphs.storage.data[glyphs.next].id == kAatDeletedGlyph) {
            otGlyphsDrop(&glyphs);
            continue;
        }
        shape->positions.data[glyphs.done] = shape->positions.data[glyphs.next];
        otGlyphsKeep(&glyphs, 1);
    }
    otGlyphsFinish(&glyphs);
}

void applyLookups(OtShape* shape) {
    OtGlyphs& glyphs = shape->glyphs;
    uint64_t starting = shape->plan->startingLookups;
    shape->starts.isValid = false;
    if ((starting & shape->lookups) != 0 && glyphs.end >= kOtStartsMin)
        otStartsOpen(&shape->starts, glyphs.storage.data, glyphs.end, starting);
    OtApply apply;
    apply.shape = shape;
    apply.applyFn = applyPositioning;
    apply.layout = OtLayout_Positioning;
    apply.nesting = 0;
    RawArray<OtPlanLookup>& lookups = shape->plan->lookups[OtLayout_Positioning];
    for (uint32_t k = otNextLookup(shape->lookups, 0); k < lookups.count && shape->budget > 0;
            k = otNextLookup(shape->lookups, k + 1)) {
        OtPlanLookup& lookup = lookups.data[k];
        otApplySetLookup(&apply, lookup);
        if (lookup.lookup->isKerning && !shape->isVertical) {
            applyKerning(&apply, lookup);
            continue;
        }
        moveTo(&apply, 0);
        while (shape->budget > 0) {
            uint32_t at = otApplyNextStart(&apply, lookup);
            if (at == glyphs.end)
                break;
            moveTo(&apply, at);
            --shape->budget;
            if (!otApplyLookup(&apply))
                moveTo(&apply, at + 1);
        }
    }
    otGlyphsBegin(&glyphs);
}

} // namespace

void otShapePosition(OtShape* shape) {
    const OtPlan* plan = shape->plan;
    placeGlyphs(shape);
    if (plan->hasPositioning && shape->lookups != 0)
        applyLookups(shape);
    if (plan->kerns != nullptr)
        aatShapeKern(shape);
    if (shape->face->apple.tracking.size != 0)
        aatShapeTrack(shape);

    OtGlyph* data = shape->glyphs.storage.data;
    OtPosition* positions = shape->positions.data;
    uint32_t count = shape->glyphs.end;
    bool isForward = shape->isVertical || shape->direction == PrTextDirection_Ltr;
    bool hangs = marksHang(shape);
    bool hasMarks = plan->losesMarks && !plan->losesMarksFirst && (shape->flags & OtGlyphFlag_Mark) != 0;
    for (uint32_t i = 0; hasMarks && i < count; ++i) {
        if (otIsMark(data[i]))
            removeAdvance(&positions[i], hangs);
    }
    for (uint32_t i = 0; (shape->traits & OtTrait_Ignorable) != 0 && i < count; ++i) {
        if ((data[i].traits & OtTrait_Ignorable) != 0)
            positions[i] = OtPosition{.parent = positions[i].parent, .attachment = positions[i].attachment};
    }
    // Right to left, the marks after a glyph are resolved before it, so that each sums the advances that it sees.
    for (uint32_t i = 0; shape->hasAttachments && i < count; ++i)
        resolveAttachment(shape, isForward ? i : count - 1 - i, kMaxAttachments);
    if (plan->placesMarks && (shape->traits & OtTrait_Mark) != 0)
        otShapePlaceMarks(shape);
    if (shape->hasDeleted)
        dropDeleted(shape);
    if (shape->hasStretch)
        otShapeStretch(shape);
}

} // namespace pr_impl
