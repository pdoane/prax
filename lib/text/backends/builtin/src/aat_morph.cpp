#include "text/backends/builtin/src/aat_morph.h"

#include "pr/mem.h"
#include "pr/sort.h"

namespace pr_impl {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Features

// The feature types that are not only reached through the mapping below.
constexpr uint16_t kLetterCase = 3;             // replaced by kLowerCase
constexpr uint16_t kLetterCaseSmallCaps = 3;
constexpr uint16_t kCharacterAlternatives = 17;
constexpr uint16_t kLowerCase = 37;
constexpr uint16_t kLowerCaseSmallCaps = 1;
constexpr uint16_t kLanguageTag = 39;

// A feature type and one of its settings, which a font may have in a chain.
struct Setting {
    uint16_t type;
    uint16_t selector;
    bool isExclusive;           // the type has one setting at a time, rather than each on or off
};

// The settings that turn an OpenType feature on and off.
struct Mapping {
    uint32_t tag;
    uint8_t type;
    uint8_t on;
    uint8_t off;
};

constexpr Mapping kMappings[] = {
    {PR_FONT_TAG('a', 'f', 'r', 'c'), 11, 1, 0}, {PR_FONT_TAG('c', '2', 'p', 'c'), 38, 2, 0},
    {PR_FONT_TAG('c', '2', 's', 'c'), 38, 1, 0}, {PR_FONT_TAG('c', 'a', 'l', 't'), 36, 0, 1},
    {PR_FONT_TAG('c', 'a', 's', 'e'), 33, 0, 1}, {PR_FONT_TAG('c', 'l', 'i', 'g'), 1, 18, 19},
    {PR_FONT_TAG('c', 'p', 's', 'p'), 33, 2, 3}, {PR_FONT_TAG('c', 's', 'w', 'h'), 36, 4, 5},
    {PR_FONT_TAG('d', 'l', 'i', 'g'), 1, 4, 5}, {PR_FONT_TAG('e', 'x', 'p', 't'), 20, 10, 16},
    {PR_FONT_TAG('f', 'r', 'a', 'c'), 11, 2, 0}, {PR_FONT_TAG('f', 'w', 'i', 'd'), 22, 1, 7},
    {PR_FONT_TAG('h', 'a', 'l', 't'), 22, 6, 7}, {PR_FONT_TAG('h', 'i', 's', 't'), 40, 0, 1},
    {PR_FONT_TAG('h', 'k', 'n', 'a'), 34, 0, 1}, {PR_FONT_TAG('h', 'l', 'i', 'g'), 1, 20, 21},
    {PR_FONT_TAG('h', 'n', 'g', 'l'), 23, 1, 0}, {PR_FONT_TAG('h', 'o', 'j', 'o'), 20, 12, 16},
    {PR_FONT_TAG('h', 'w', 'i', 'd'), 22, 2, 7}, {PR_FONT_TAG('i', 't', 'a', 'l'), 32, 2, 3},
    {PR_FONT_TAG('j', 'p', '0', '4'), 20, 11, 16}, {PR_FONT_TAG('j', 'p', '7', '8'), 20, 2, 16},
    {PR_FONT_TAG('j', 'p', '8', '3'), 20, 3, 16}, {PR_FONT_TAG('j', 'p', '9', '0'), 20, 4, 16},
    {PR_FONT_TAG('l', 'i', 'g', 'a'), 1, 2, 3}, {PR_FONT_TAG('l', 'n', 'u', 'm'), 21, 1, 2},
    {PR_FONT_TAG('m', 'g', 'r', 'k'), 15, 10, 11}, {PR_FONT_TAG('n', 'l', 'c', 'k'), 20, 13, 16},
    {PR_FONT_TAG('o', 'n', 'u', 'm'), 21, 0, 2}, {PR_FONT_TAG('o', 'r', 'd', 'n'), 10, 3, 0},
    {PR_FONT_TAG('p', 'a', 'l', 't'), 22, 5, 7}, {PR_FONT_TAG('p', 'c', 'a', 'p'), 37, 2, 0},
    {PR_FONT_TAG('p', 'k', 'n', 'a'), 22, 0, 7}, {PR_FONT_TAG('p', 'n', 'u', 'm'), 6, 1, 4},
    {PR_FONT_TAG('p', 'w', 'i', 'd'), 22, 0, 7}, {PR_FONT_TAG('q', 'w', 'i', 'd'), 22, 4, 7},
    {PR_FONT_TAG('r', 'l', 'i', 'g'), 1, 0, 1}, {PR_FONT_TAG('r', 'u', 'b', 'y'), 28, 2, 3},
    {PR_FONT_TAG('s', 'i', 'n', 'f'), 10, 4, 0}, {PR_FONT_TAG('s', 'm', 'c', 'p'), 37, 1, 0},
    {PR_FONT_TAG('s', 'm', 'p', 'l'), 20, 1, 16}, {PR_FONT_TAG('s', 's', '0', '1'), 35, 2, 3},
    {PR_FONT_TAG('s', 's', '0', '2'), 35, 4, 5}, {PR_FONT_TAG('s', 's', '0', '3'), 35, 6, 7},
    {PR_FONT_TAG('s', 's', '0', '4'), 35, 8, 9}, {PR_FONT_TAG('s', 's', '0', '5'), 35, 10, 11},
    {PR_FONT_TAG('s', 's', '0', '6'), 35, 12, 13}, {PR_FONT_TAG('s', 's', '0', '7'), 35, 14, 15},
    {PR_FONT_TAG('s', 's', '0', '8'), 35, 16, 17}, {PR_FONT_TAG('s', 's', '0', '9'), 35, 18, 19},
    {PR_FONT_TAG('s', 's', '1', '0'), 35, 20, 21}, {PR_FONT_TAG('s', 's', '1', '1'), 35, 22, 23},
    {PR_FONT_TAG('s', 's', '1', '2'), 35, 24, 25}, {PR_FONT_TAG('s', 's', '1', '3'), 35, 26, 27},
    {PR_FONT_TAG('s', 's', '1', '4'), 35, 28, 29}, {PR_FONT_TAG('s', 's', '1', '5'), 35, 30, 31},
    {PR_FONT_TAG('s', 's', '1', '6'), 35, 32, 33}, {PR_FONT_TAG('s', 's', '1', '7'), 35, 34, 35},
    {PR_FONT_TAG('s', 's', '1', '8'), 35, 36, 37}, {PR_FONT_TAG('s', 's', '1', '9'), 35, 38, 39},
    {PR_FONT_TAG('s', 's', '2', '0'), 35, 40, 41}, {PR_FONT_TAG('s', 'u', 'b', 's'), 10, 2, 0},
    {PR_FONT_TAG('s', 'u', 'p', 's'), 10, 1, 0}, {PR_FONT_TAG('s', 'w', 's', 'h'), 36, 2, 3},
    {PR_FONT_TAG('t', 'i', 't', 'l'), 19, 4, 0}, {PR_FONT_TAG('t', 'n', 'a', 'm'), 20, 14, 16},
    {PR_FONT_TAG('t', 'n', 'u', 'm'), 6, 0, 4}, {PR_FONT_TAG('t', 'r', 'a', 'd'), 20, 0, 16},
    {PR_FONT_TAG('t', 'w', 'i', 'd'), 22, 3, 7}, {PR_FONT_TAG('u', 'n', 'i', 'c'), 3, 14, 15},
    {PR_FONT_TAG('v', 'a', 'l', 't'), 22, 5, 7}, {PR_FONT_TAG('v', 'e', 'r', 't'), 4, 0, 1},
    {PR_FONT_TAG('v', 'h', 'a', 'l'), 22, 6, 7}, {PR_FONT_TAG('v', 'k', 'n', 'a'), 34, 2, 3},
    {PR_FONT_TAG('v', 'p', 'a', 'l'), 22, 5, 7}, {PR_FONT_TAG('v', 'r', 't', '2'), 4, 0, 1},
    {PR_FONT_TAG('v', 'r', 't', 'r'), 4, 2, 3}, {PR_FONT_TAG('z', 'e', 'r', 'o'), 14, 4, 5},
};

// Returns the record of a feature type in the feat table, or an empty table if the font does not have it.
OtTable findType(OtTable features, uint16_t type) {
    constexpr uint32_t kRecordSize = 12;
    uint32_t count = features.recordsAt(12, features.uint16At(4), kRecordSize);
    for (uint32_t i = 0; i < count; ++i) {
        OtTable record = features.from(12 + uint64_t(i) * kRecordSize);
        if (record.uint16At(0) == type && record.uint16At(2) != 0)
            return record;
    }
    return OtTable{};
}

// Finds the setting that a feature stands for. Returns false if the font has none.
bool findSetting(OtTable features, const OtFeature& feature, Setting* out) {
    constexpr uint16_t kExclusive = 0x8000;
    if (feature.tag == PR_FONT_TAG('a', 'a', 'l', 't')) {
        *out = Setting{.type = kCharacterAlternatives, .selector = uint16_t(feature.value), .isExclusive = true};
        return findType(features, kCharacterAlternatives).size != 0;
    }
    for (const Mapping& mapping : kMappings) {
        if (mapping.tag != feature.tag)
            continue;
        OtTable type = findType(features, mapping.type);
        if (type.size == 0 && mapping.type == kLowerCase && mapping.on == kLowerCaseSmallCaps)
            type = findType(features, kLetterCase);
        *out = Setting{
            .type = mapping.type,
            .selector = feature.value != 0 ? mapping.on : mapping.off,
            .isExclusive = (type.uint16At(8) & kExclusive) != 0,
        };
        return type.size != 0;
    }
    return false;
}

// Returns true if the language tag `index` of ltag is the locale's, or is less specific than it.
bool isLanguage(OtTable languages, uint32_t index, PrLocale locale) {
    if (locale == 0 || index >= languages.uint32At(8))
        return false;
    char tag[kPrLocaleMaxTag];
    uint32_t length = prLocaleTag(locale, tag);
    OtTable own = languages.from(languages.uint16At(12 + uint64_t(index) * 4));
    uint32_t ownLength = languages.uint16At(12 + uint64_t(index) * 4 + 2);
    if (ownLength == 0 || ownLength > length || ownLength > own.size || (ownLength < length && tag[ownLength] != '-'))
        return false;
    auto lower = [](uint8_t c) { return c >= 'A' && c <= 'Z' ? uint8_t(c + 32) : c; };
    for (uint32_t i = 0; i < ownLength; ++i) {
        uint8_t c = own.uint8At(i) == '_' ? uint8_t('-') : own.uint8At(i);
        if (lower(c) != lower(uint8_t(tag[i])))
            return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Ranges

// Finds the ranges of the run that differ in their features, and the flags of the chains in each.
void findRanges(OtShape* shape) {
    const OtPlan* plan = shape->plan;
    const PrTextRun* run = shape->run;
    shape->ranges.clear();
    shape->ranges.push(0);
    shape->rangeFlags.clear();
    for (uint32_t i = 0; i < run->featureCount; ++i) {
        const PrTextFeature& feature = run->features[i];
        if (shape->features.data[i].isWhole || feature.start >= feature.end)
            continue;
        shape->ranges.push(feature.start);
        if (feature.end < run->text.size)
            shape->ranges.push(feature.end);
    }
    if (shape->ranges.count == 1) {
        shape->rangeFlags.append(plan->chainFlags.data, plan->chainFlags.count);
        return;
    }
    stableSortItems(shape->ranges.span(), [](uint32_t a, uint32_t b) { return a < b; });
    RawArray<OtFeature> active{};
    for (uint32_t start : shape->ranges) {
        active.clear();
        for (uint32_t i = 0; i < run->featureCount; ++i) {
            const PrTextFeature& feature = run->features[i];
            if (feature.start <= start && start < feature.end)
                active.push(shape->features.data[i]);
        }
        aatReadChainFlags(&shape->face->apple, run->locale, active.data, active.count, &shape->rangeFlags);
    }
    active.reset();
}

// Returns true if the subtable applies at a glyph from the character at `cluster`.
bool appliesAt(const OtShape* shape, const AatMorph& morph, uint32_t cluster) {
    uint32_t range = shape->ranges.count - 1;
    while (range > 0 && shape->ranges.data[range] > cluster)
        --range;
    return (shape->rangeFlags.data[range * shape->plan->chainFlags.count + morph.chain] & morph.flags) != 0;
}

bool appliesAnywhere(const OtShape* shape, const AatMorph& morph) {
    uint32_t flags = 0;
    for (uint32_t i = morph.chain; i < shape->rangeFlags.count; i += shape->plan->chainFlags.count)
        flags |= shape->rangeFlags.data[i];
    return (flags & morph.flags) != 0;
}

// ---------------------------------------------------------------------------------------------------------------------
// Subtables

// Changes a glyph to `id`.
void setGlyph(OtShape* shape, OtGlyph& glyph, uint16_t id) {
    const OtPlanGlyph& known = otPlanGlyph(shape->plan, shape->font, shape->face, id);
    glyph.id = id;
    // Nothing is known of a glyph past the font's, which only the later subtables have a use for.
    glyph.lookups = id < shape->face->apple.glyphCount ? known.lookups[OtLayout_Substitution] : UINT64_MAX;
    shape->lookups |= glyph.lookups;
    if (shape->face->glyphClasses.size != 0)
        glyph.flags = known.flags;
    shape->hasDeleted = shape->hasDeleted || id == kAatDeletedGlyph;
}

// Runs the machine of a subtable over the glyphs. `transition` is called with each entry, while the glyph that it is
// for is the next one, or, at the end of the text, no glyph is. It may output, insert and go back to glyphs.
template <typename Transition>
void runMachine(OtShape* shape, AatMorph& morph, uint64_t bit, Transition transition) {
    OtGlyphs& glyphs = shape->glyphs;
    AatMachine& machine = morph.machine;
    bool hasRanges = shape->ranges.count > 1;
    uint64_t state = machine.states;
    otGlyphsBegin(&glyphs);
    for (;;) {
        // Most glyphs do nothing in the first state.
        if (state == machine.states) {
            const OtGlyph* data = glyphs.storage.data;
            uint32_t at = glyphs.next;
            while (at < glyphs.end && (data[at].lookups & bit) == 0)
                ++at;
            otGlyphsKeep(&glyphs, at - glyphs.next);
        }
        bool isEnd = glyphs.next == glyphs.end;
        const OtGlyph* next = glyphs.storage.data + glyphs.next;
        if (!isEnd && hasRanges && !appliesAt(shape, morph, next->cluster)) {
            state = machine.states;
            otGlyphsKeep(&glyphs, 1);
            continue;
        }
        uint32_t classIndex = isEnd ? uint32_t(AatClass_EndOfText) : aatMachineClass(&machine, next->id);
        AatEntry entry = aatMachineEntry(&machine, state, classIndex);
        transition(entry);
        state = entry.state;
        if (glyphs.next == glyphs.end)
            break;
        // The states of a font may stay at a glyph without end.
        if ((entry.flags & kAatDontAdvance) == 0 || shape->budget-- <= 0)
            otGlyphsKeep(&glyphs, 1);
    }
    otGlyphsFinish(&glyphs);
}

// Moves up to two glyphs at each end of the marked glyphs to the other end.
void applyRearrange(OtShape* shape, AatMorph& morph, uint64_t bit) {
    constexpr uint16_t kMarkLast = 0x2000;
    // For each verb: how many glyphs at the start move, in the high four bits, and how many at the end. Three is two
    // that trade places.
    static const uint8_t kVerbs[16] = {
        0x00, 0x10, 0x01, 0x11, 0x20, 0x30, 0x02, 0x03, 0x12, 0x13, 0x21, 0x31, 0x22, 0x32, 0x23, 0x33,
    };
    // The most glyphs that move past others.
    constexpr uint32_t kMaxLength = 64;
    OtGlyphs& glyphs = shape->glyphs;
    uint32_t first = 0;
    uint32_t end = 0;
    runMachine(shape, morph, bit, [&](const AatEntry& entry) {
        uint32_t at = glyphs.next;
        uint32_t after = at + (at < glyphs.end ? 1 : 0);
        if ((entry.flags & kAatMark) != 0)
            first = at;
        if ((entry.flags & kMarkLast) != 0)
            end = after;
        uint32_t verb = kVerbs[entry.flags & 0xf];
        uint32_t startCount = verb >> 4 < 2 ? verb >> 4 : 2;
        uint32_t endCount = (verb & 0xf) < 2 ? verb & 0xf : 2;
        if (verb == 0 || first >= end || end - first < startCount + endCount || end - first > kMaxLength)
            return;
        otGlyphsMoveTo(&glyphs, after);
        otGlyphsMergeOutput(&glyphs, first, after);
        otGlyphsMoveTo(&glyphs, at);
        OtGlyph* data = glyphs.storage.data;
        OtGlyph starts[2];
        OtGlyph ends[2];
        for (uint32_t i = 0; i < startCount; ++i)
            starts[verb >> 4 == 3 ? 1 - i : i] = data[first + i];
        for (uint32_t i = 0; i < endCount; ++i)
            ends[(verb & 0xf) == 3 ? 1 - i : i] = data[end - endCount + i];
        prMemMove(data + first + endCount, data + first + startCount,
            size_t(end - first - startCount - endCount) * sizeof(OtGlyph));
        for (uint32_t i = 0; i < endCount; ++i)
            data[first + i] = ends[i];
        for (uint32_t i = 0; i < startCount; ++i)
            data[end - startCount + i] = starts[i];
    });
}

// Replaces the marked glyph and the current one, each through a table that the entry chooses.
void applyContextual(OtShape* shape, AatMorph& morph, uint64_t bit) {
    OtGlyphs& glyphs = shape->glyphs;
    OtTable table = morph.table;
    OtTable lookups = morph.isExtended ? table.follow32(16) : OtTable{};
    uint32_t mark = UINT32_MAX;
    auto replace = [&](uint32_t at, uint16_t value) {
        OtGlyph& glyph = glyphs.storage.data[at];
        uint32_t id = kAatMissing;
        if (morph.isExtended && value != 0xffff) {
            id = aatLookup(lookups.from(lookups.uint32At(uint64_t(value) * 4)), glyph.id, morph.machine.glyphCount, 2);
        } else if (!morph.isExtended && value != 0) {
            // The value is the word offset of the glyph's own replacement less the glyph, and may be negative.
            int32_t word = int32_t(int16_t(value)) + glyph.id;
            uint16_t found = word > 0 ? table.uint16At(uint64_t(word) * 2) : uint16_t(0);
            id = found != 0 ? found : kAatMissing;
        }
        if (id != kAatMissing)
            setGlyph(shape, glyph, uint16_t(id));
    };
    runMachine(shape, morph, bit, [&](const AatEntry& entry) {
        // Core Text does nothing at the end of the text without a mark.
        if (glyphs.next == glyphs.end && mark == UINT32_MAX)
            return;
        // The first glyph is marked until another is.
        replace(mark != UINT32_MAX ? mark : 0, entry.values[0]);
        replace(glyphs.next < glyphs.end ? glyphs.next : glyphs.end - 1, entry.values[1]);
        if ((entry.flags & kAatMark) != 0)
            mark = glyphs.next < glyphs.end ? glyphs.next : glyphs.end - 1;
    });
}

// Replaces the marked glyphs with ligatures of them. The ligature is at the place of its first glyph, and the others
// are deleted.
void applyLigature(OtShape* shape, AatMorph& morph, uint64_t bit) {
    constexpr uint16_t kPerform = 0x2000;       // in the flags of an entry of morx
    constexpr uint16_t kActionOffset = 0x3fff;  // in those of mort, whose actions are at an offset
    constexpr uint32_t kActionLast = 0x80000000;
    constexpr uint32_t kActionStore = 0x40000000;
    constexpr uint32_t kMaxMarks = 64;          // a power of two. An older mark is lost to a newer
    OtGlyphs& glyphs = shape->glyphs;
    OtTable table = morph.table;
    bool isExtended = morph.isExtended;
    OtTable actions = isExtended ? table.follow32(16) : table;
    OtTable components = isExtended ? table.follow32(20) : table;
    OtTable ligatures = isExtended ? table.follow32(24) : table;
    uint32_t marks[kMaxMarks];
    uint32_t markCount = 0;
    auto markAt = [&](uint32_t i) -> uint32_t& { return marks[i % kMaxMarks]; };
    runMachine(shape, morph, bit, [&](const AatEntry& entry) {
        // A glyph that the machine stays at is marked once.
        if ((entry.flags & kAatMark) != 0) {
            if (markCount != 0 && markAt(markCount - 1) == glyphs.done)
                --markCount;
            markAt(markCount++) = glyphs.done;
        }
        bool performs = (entry.flags & (isExtended ? kPerform : kActionOffset)) != 0;
        if (!performs || markCount == 0 || glyphs.next == glyphs.end)
            return;
        uint32_t end = glyphs.done;
        uint64_t action = isExtended ? uint64_t(entry.values[0]) * 4 : entry.flags & kActionOffset;
        uint32_t cursor = markCount;
        uint32_t sum = 0;
        for (uint32_t bits = 0; (bits & kActionLast) == 0; action += 4) {
            if (cursor == 0 || action + 4 > actions.size) {
                markCount = 0;
                break;
            }
            --cursor;
            otGlyphsMoveTo(&glyphs, markAt(cursor));
            bits = actions.uint32At(action);
            // A signed offset of 30 bits, which the glyph is added to for the index of its component.
            int32_t offset = int32_t(bits << 2) >> 2;
            int64_t component = int64_t(offset) + glyphs.storage.data[glyphs.next].id;
            if (component >= 0)
                sum += components.uint16At(uint64_t(component) * 2);
            if ((bits & (kActionLast | kActionStore)) == 0)
                continue;
            setGlyph(shape, glyphs.storage.data[glyphs.next], ligatures.uint16At(isExtended ? uint64_t(sum) * 2 : sum));
            otGlyphsKeep(&glyphs, 1);
            uint32_t ligatureEnd = markAt(markCount - 1) + 1;
            while (markCount - 1 > cursor) {
                otGlyphsMoveTo(&glyphs, markAt(--markCount));
                setGlyph(shape, glyphs.storage.data[glyphs.next], kAatDeletedGlyph);
                otGlyphsKeep(&glyphs, 1);
            }
            otGlyphsMoveTo(&glyphs, ligatureEnd);
            otGlyphsMergeOutput(&glyphs, markAt(cursor), glyphs.done);
        }
        otGlyphsMoveTo(&glyphs, end);
    });
}

// Replaces each glyph that the subtable lists.
void applyReplace(OtShape* shape, const AatMorph& morph, uint64_t bit) {
    OtGlyph* data = shape->glyphs.storage.data;
    bool hasRanges = shape->ranges.count > 1;
    for (uint32_t i = 0; i < shape->glyphs.end; ++i) {
        if ((data[i].lookups & bit) == 0 || (hasRanges && !appliesAt(shape, morph, data[i].cluster)))
            continue;
        uint32_t id = aatLookup(morph.table, data[i].id, shape->face->apple.glyphCount, 2);
        if (id != kAatMissing)
            setGlyph(shape, data[i], uint16_t(id));
    }
}

// Inserts glyphs before or after the marked glyph and the current one.
void applyInsert(OtShape* shape, AatMorph& morph, uint64_t bit) {
    constexpr uint16_t kCurrentBefore = 0x0800;
    constexpr uint16_t kMarkedBefore = 0x0400;
    OtGlyphs& glyphs = shape->glyphs;
    OtTable inserted = morph.isExtended ? morph.table.follow32(16) : morph.table.follow16(8);
    uint32_t mark = 0;
    // Inserts beside the next glyph, or after the last at the end of the text. The new glyphs are of the characters of
    // the glyph that they are beside. Returns false if the run may not grow so much.
    auto insert = [&](uint32_t first, uint32_t count, bool isBefore) {
        bool isEnd = glyphs.next == glyphs.end;
        if (glyphs.done + glyphs.remaining() + count > shape->maxGlyphs || (isEnd && glyphs.done == 0))
            return false;
        shape->budget -= int32_t(count);
        OtGlyph glyph = glyphs.storage.data[isEnd ? glyphs.done - 1 : glyphs.next];
        if (!isEnd && !isBefore)
            otGlyphsKeep(&glyphs, 1);
        otGlyphsReserve(&glyphs, count);
        for (uint32_t i = 0; i < count; ++i) {
            setGlyph(shape, glyph, inserted.uint16At((uint64_t(first) + i) * 2));
            glyphs.storage.data[glyphs.done++] = glyph;
        }
        return true;
    };
    runMachine(shape, morph, bit, [&](const AatEntry& entry) {
        uint32_t at = glyphs.done;
        uint32_t count = entry.flags & 0x1f;
        if (entry.values[1] != 0xffff && count != 0) {
            otGlyphsMoveTo(&glyphs, mark);
            bool isDone = insert(entry.values[1], count, (entry.flags & kMarkedBefore) != 0);
            otGlyphsMoveTo(&glyphs, isDone ? at + count : at);
        }
        if ((entry.flags & kAatMark) != 0)
            mark = at;
        count = entry.flags >> 5 & 0x1f;
        if (entry.values[0] == 0xffff || count == 0)
            return;
        at = glyphs.done;
        // A machine that stays at its glyph reads the glyphs that it inserted next.
        if (insert(entry.values[0], count, (entry.flags & kCurrentBefore) != 0))
            otGlyphsMoveTo(&glyphs, (entry.flags & kAatDontAdvance) != 0 ? at : at + count);
    });
}

} // namespace

void aatReadChainFlags(const AatFace* face, PrLocale locale, const OtFeature* PR_NULLABLE features, uint32_t count,
        RawArray<uint32_t>* out) {
    RawArray<Setting> settings{};
    for (uint32_t i = 0; i < count; ++i) {
        Setting setting;
        if (!findSetting(face->features, features[i], &setting))
            continue;
        // The settings that are on or off are in pairs, which differ in their lowest bit.
        uint32_t at = 0;
        while (at < settings.count && (settings.data[at].type != setting.type ||
                (!setting.isExclusive && (settings.data[at].selector ^ setting.selector) > 1)))
            ++at;
        if (at == settings.count)
            settings.push(setting);
        else
            settings.data[at] = setting;
    }
    auto isAsked = [&](uint16_t type, uint16_t selector) {
        for (const Setting& setting : settings) {
            if (setting.type == type && setting.selector == selector)
                return true;
        }
        return false;
    };
    for (const AatChain& chain : face->chains) {
        uint32_t flags = chain.defaultFlags;
        for (uint32_t i = 0; i < chain.featureCount; ++i) {
            uint64_t at = uint64_t(i) * 12;
            uint16_t type = chain.features.uint16At(at);
            uint16_t selector = chain.features.uint16At(at + 2);
            bool applies = isAsked(type, selector) ||
                (type == kLetterCase && selector == kLetterCaseSmallCaps && isAsked(kLowerCase, kLowerCaseSmallCaps)) ||
                (type == kLanguageTag && selector != 0 && isLanguage(face->languages, selector - 1u, locale));
            if (applies)
                flags = (flags & chain.features.uint32At(at + 8)) | chain.features.uint32At(at + 4);
        }
        out->push(flags);
    }
    settings.reset();
}

void aatShapeSubstitute(OtShape* shape) {
    findRanges(shape);
    AatFace& face = shape->face->apple;
    OtGlyphs& glyphs = shape->glyphs;
    // Whether the glyphs are in the opposite of their own order, for a subtable that reads them so.
    bool isReversed = false;
    auto reverse = [&] {
        reverseItems(Span<OtGlyph>(glyphs.storage.data, glyphs.end));
        isReversed = !isReversed;
    };
    for (uint32_t i = 0; i < face.morphs.count && glyphs.end != 0; ++i) {
        AatMorph& morph = face.morphs.data[i];
        uint64_t bit = otLookupBit(i);
        if ((shape->lookups & bit) == 0 || !appliesAnywhere(shape, morph) ||
                (!morph.isAnyDirection && morph.isVertical != shape->isVertical))
            continue;
        bool isBackward = shape->direction == PrTextDirection_Rtl;
        if ((morph.isLogical ? morph.isBackward : morph.isBackward != isBackward) != isReversed)
            reverse();
        switch (morph.kind) {
            case AatMorphKind_Rearrange:
                applyRearrange(shape, morph, bit);
                break;
            case AatMorphKind_Contextual:
                applyContextual(shape, morph, bit);
                break;
            case AatMorphKind_Ligature:
                applyLigature(shape, morph, bit);
                break;
            case AatMorphKind_Replace:
                applyReplace(shape, morph, bit);
                break;
            default:
                applyInsert(shape, morph, bit);
                break;
        }
    }
    if (isReversed)
        reverse();
    // Only the machines that kern have a use for the deleted glyphs.
    if (!shape->hasDeleted || shape->plan->kerns != nullptr)
        return;
    otGlyphsBegin(&glyphs);
    while (glyphs.next < glyphs.end) {
        if (glyphs.storage.data[glyphs.next].id == kAatDeletedGlyph)
            otGlyphsDrop(&glyphs);
        else
            otGlyphsKeep(&glyphs, 1);
    }
    otGlyphsFinish(&glyphs);
    shape->hasDeleted = false;
}

} // namespace pr_impl
