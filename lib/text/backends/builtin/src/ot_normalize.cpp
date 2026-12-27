// Normalizing the characters of a run to those that the font has glyphs for.
//
// A font may have a glyph for a letter with its marks, or position the marks on the letter's own glyph, or both.
// Unicode calls the two spellings equivalent (UAX #15), so either is shaped as the one that the font has. A run is
// decomposed around its marks, the marks are ordered, and then each that the font has a composite for is composed.

#include "text/backends/builtin/src/ot_normalize.h"

#include "pr/font.h"
#include "pr/unicode.h"
#include "pr/unicode_normalization.h"

namespace pr_impl {

namespace {

// The most marks on a base whose order is fixed, which bounds the work on a text that stacks marks without end.
constexpr uint32_t kMaxOrderedMarks = 32;

constexpr uint32_t kGraphemeJoiner = 0x34f;

// The Khmer vowel sign e, which is drawn before its base.
constexpr uint32_t kKhmerPrebase = 0x17c1;

// The classes that the marks of the Arabic modifiers take once they are before the other marks of their base. They are
// below those of every other Arabic mark.
constexpr uint8_t kModifierBelow = 22;
constexpr uint8_t kModifierAbove = 26;

// The class that orders a mark among the marks of its base. It is the canonical combining class, except where that
// order, which only has to be the same everywhere, is not the one that fonts expect their marks in.
uint8_t orderingClass(uint32_t codePoint) {
    // These vowel signs and subjoined letters come after every mark that belongs to their consonant.
    if (codePoint == 0x1a60 || codePoint == 0xfc6)
        return 254;
    if (codePoint == 0xf39)
        return 127;
    uint8_t combining = prUnicodeCombiningClass(codePoint);
    // Hebrew: the points in the order of the SBL Hebrew specification, from class 10 on.
    static const uint8_t kHebrew[] = {22, 15, 16, 17, 23, 18, 19, 20, 21, 14, 24, 12, 25, 13, 10, 11, 26};
    if (combining >= 10 && combining <= 26)
        return kHebrew[combining - 10];
    switch (combining) {
        // Arabic: the shadda comes before the vowels, whose canonical classes are 27 to 32.
        case 27:
        case 28:
        case 29:
        case 30:
        case 31:
        case 32:
            return uint8_t(combining + 1);
        case 33:
            return 27;
        // Telugu: the length marks come before the other marks.
        case 84:
            return 4;
        case 91:
            return 5;
        // Thai: the phinthu comes after the vowels below.
        case 103:
            return 3;
        // Tibetan: the vowels below come before those above.
        case 130:
            return 132;
        case 132:
            return 131;
        default:
            return combining;
    }
}

// Returns true for a letter that the fonts for the Indic scripts have as a letter of its own, though it has parts.
bool isIndicWhole(uint32_t codePoint) {
    return codePoint == 0x931 || codePoint == 0x9dc || codePoint == 0x9dd || codePoint == 0xb94;
}

// Returns true for a Khmer vowel sign that has a part before the base, which the character of that part alone draws.
bool isKhmerSplit(uint32_t codePoint) {
    return (codePoint >= 0x17be && codePoint <= 0x17c0) || codePoint == 0x17c4 || codePoint == 0x17c5;
}

// Composes two characters. A font for Hebrew that positions no marks has them in the presentation forms of its letters,
// which Unicode leaves out of composition.
bool compose(const OtShape* shape, uint32_t first, uint32_t second, uint32_t* composite) {
    if (prUnicodeCompose(first, second, composite))
        return true;
    // The Bengali letter yya, which Unicode leaves out of composition.
    if (shape->plan->rules == OtScriptRules_Indic && first == 0x9af && second == 0x9bc) {
        *composite = 0x9df;
        return true;
    }
    if (shape->plan->rules != OtScriptRules_Hebrew || shape->plan->hasMarkPositioning)
        return false;
    struct Form {
        uint16_t first;
        uint16_t second;
        uint16_t composite;
    };
    static const Form kForms[] = {
        {0x5d9, 0x5b4, 0xfb1d}, {0x5f2, 0x5b7, 0xfb1f}, {0x5d0, 0x5b7, 0xfb2e}, {0x5d0, 0x5b8, 0xfb2f},
        {0x5d5, 0x5b9, 0xfb4b}, {0xfb2a, 0x5bc, 0xfb2c}, {0xfb2b, 0x5bc, 0xfb2d}, {0x5d1, 0x5bf, 0xfb4c},
        {0x5db, 0x5bf, 0xfb4d}, {0x5e4, 0x5bf, 0xfb4e}, {0x5e9, 0x5c1, 0xfb2a}, {0xfb49, 0x5c1, 0xfb2c},
        {0x5e9, 0x5c2, 0xfb2b}, {0xfb49, 0x5c2, 0xfb2d},
    };
    for (const Form& form : kForms) {
        if (form.first == first && form.second == second) {
            *composite = form.composite;
            return true;
        }
    }
    // The letters with a dagesh are in the order of the letters. The gaps are at the letters that take none.
    constexpr uint32_t kWithoutDagesh = 1u << 0x07 | 1u << 0x0d | 1u << 0x0f | 1u << 0x12 | 1u << 0x15;
    if (second != 0x5bc || first < 0x5d0 || first > 0x5ea || (kWithoutDagesh >> (first - 0x5d0) & 1) != 0)
        return false;
    *composite = first - 0x5d0 + 0xfb30;
    return true;
}

// Finds the spelling of a character that has a decomposition, among those that the font has every glyph of: with the
// longest first part if `isShortest`, or with the shortest. Writes it to `out` and returns its length, or returns zero
// if there is none.
uint32_t respell(OtFace* face, uint32_t codePoint, bool isShortest, uint32_t out[kPrUnicodeDecompositionMax]) {
    uint32_t parts[kPrUnicodeDecompositionMax];
    uint32_t count = prUnicodeDecompose(codePoint, parts);
    // The first k parts, composed, for each k, or zero if they do not compose.
    uint32_t firsts[kPrUnicodeDecompositionMax + 1] = {0, parts[0]};
    for (uint32_t k = 2; k <= count; ++k) {
        if (firsts[k - 1] == 0 || !prUnicodeCompose(firsts[k - 1], parts[k - 1], &firsts[k]))
            firsts[k] = 0;
    }
    uint32_t chosen = 0;
    for (uint32_t k = count; k > 0; --k) {
        if (firsts[k] != 0 && firsts[k] != codePoint && otFaceGlyph(face, firsts[k]) != 0) {
            chosen = k;
            if (isShortest)
                break;
        }
        if (otFaceGlyph(face, parts[k - 1]) == 0)
            break;
    }
    if (chosen == 0)
        return 0;
    out[0] = firsts[chosen];
    for (uint32_t k = chosen; k < count; ++k)
        out[k - chosen + 1] = parts[k];
    return count - chosen + 1;
}

// Outputs the current character as the characters that spell it in the font.
void decomposeCurrent(OtShape* shape, bool isShortest) {
    OtGlyphs& glyphs = shape->glyphs;
    OtGlyph& current = glyphs.storage.data[glyphs.next];
    uint32_t parts[kPrUnicodeDecompositionMax];
    uint32_t count = 0;
    if ((current.traits & OtTrait_Decomposes) != 0 && (current.id == 0 || !isShortest) &&
            !(shape->plan->rules == OtScriptRules_Indic && isIndicWhole(current.codePoint))) {
        count = respell(shape->face, current.codePoint, isShortest, parts);
    } else if (shape->plan->rules == OtScriptRules_Khmer && isKhmerSplit(current.codePoint) && current.id != 0 &&
            otFaceGlyph(shape->face, kKhmerPrebase) != 0) {
        parts[0] = kKhmerPrebase;
        parts[1] = current.codePoint;
        count = 2;
    }
    if (count != 0) {
        OtGlyph source = current;
        ++glyphs.next;
        otGlyphsReserve(&glyphs, count);
        for (uint32_t i = 0; i < count; ++i) {
            OtGlyph part = source;
            otGlyphSetCharacter(&part, shape->face, parts[i]);
            shape->traits |= part.traits;
            glyphs.storage.data[glyphs.done++] = part;
        }
        return;
    }
    if ((current.traits & OtTrait_SpaceFallback) != 0) {
        current.id = otFaceGlyph(shape->face, ' ');
        if (current.id == 0)
            current.traits &= OtTraits(~OtTrait_SpaceFallback);
    }
    otGlyphsKeep(&glyphs, 1);
}

// Outputs the next `count` characters, which have variation selectors among them, as the glyphs that the font's
// character map gives their variation sequences.
void selectVariations(OtShape* shape, uint32_t count) {
    OtGlyphs& glyphs = shape->glyphs;
    OtGlyph* data = glyphs.storage.data;
    uint32_t end = glyphs.next + count;
    while (glyphs.next < end) {
        OtGlyph& current = data[glyphs.next];
        if (glyphs.next + 1 == end || (data[glyphs.next + 1].traits & OtTrait_VariationSelector) == 0) {
            otGlyphsKeep(&glyphs, 1);
            continue;
        }
        uint32_t selector = data[glyphs.next + 1].codePoint;
        PrFontSequenceGlyph sequence = prFontVariationSequenceGlyph(shape->face->font, current.codePoint, selector);
        if (sequence.mapping != PrFontSequenceMapping_None) {
            otGlyphsMergeInput(&glyphs, glyphs.next, glyphs.next + 2);
            current.id = sequence.glyph;
            otGlyphsKeep(&glyphs, 1);
            ++glyphs.next;
        } else {
            // The selector stays, for the font's substitutions to match.
            otGlyphsKeep(&glyphs, 2);
        }
        while (glyphs.next < end && (data[glyphs.next].traits & OtTrait_VariationSelector) != 0)
            otGlyphsKeep(&glyphs, 1);
    }
}

// Spells every character with those that the font has: one alone as a whole if it can be, and a base with marks in its
// parts, so that the marks can be put in order. The parts of a syllable are reordered, so each character of a script
// with syllables is in its parts. Returns true if a base has marks.
bool decomposeAll(OtShape* shape) {
    OtGlyphs& glyphs = shape->glyphs;
    // The jamo that a syllable is spelled with were chosen as the run was prepared.
    bool keepsWhole = shape->plan->rules == OtScriptRules_Hangul;
    bool hasMarks = false;
    bool splitsAll = otRulesAreSyllabic(shape->plan->rules);
    otGlyphsBegin(&glyphs);
    while (glyphs.next < glyphs.end) {
        const OtGlyph* data = glyphs.storage.data;
        uint32_t alone = 1;
        while (glyphs.next + alone < glyphs.end && (data[glyphs.next + alone].traits & OtTrait_Mark) == 0)
            ++alone;
        if (glyphs.next + alone < glyphs.end)
            --alone;
        // Those that the font has a glyph for stay as they are.
        for (uint32_t left = alone; left > 0;) {
            data = glyphs.storage.data;
            uint32_t kept = 0;
            while (kept < left && !splitsAll && data[glyphs.next + kept].id != 0)
                ++kept;
            otGlyphsKeep(&glyphs, kept);
            left -= kept;
            if (left != 0) {
                decomposeCurrent(shape, !splitsAll);
                --left;
            }
        }
        if (glyphs.next == glyphs.end)
            break;
        hasMarks = true;
        data = glyphs.storage.data;
        uint32_t count = 1;
        bool hasSelector = (data[glyphs.next].traits & OtTrait_VariationSelector) != 0;
        while (glyphs.next + count < glyphs.end && (data[glyphs.next + count].traits & OtTrait_Mark) != 0) {
            hasSelector = hasSelector || (data[glyphs.next + count].traits & OtTrait_VariationSelector) != 0;
            ++count;
        }
        if (hasSelector) {
            selectVariations(shape, count);
            continue;
        }
        for (uint32_t i = 0; i < count; ++i)
            decomposeCurrent(shape, keepsWhole);
    }
    otGlyphsFinish(&glyphs);
    return hasMarks;
}

// Returns true for the Arabic marks that modify their letter, which come before its other marks (UAX #53).
bool isArabicModifier(uint32_t codePoint) {
    static const uint16_t kModifiers[] = {
        0x654, 0x655, 0x658, 0x6dc, 0x6e3, 0x6e7, 0x6e8, 0x8ca, 0x8cb, 0x8cd, 0x8ce, 0x8cf, 0x8d3, 0x8f3,
    };
    for (uint16_t modifier : kModifiers) {
        if (modifier == codePoint)
            return true;
    }
    return false;
}

// Moves the modifiers that lead the marks below, and then those above, to the start of the marks [start, end) (UAX
// #53).
void orderArabicMarks(OtShape* shape, uint32_t start, uint32_t end) {
    OtGlyph* data = shape->glyphs.storage.data;
    uint32_t at = start;
    constexpr uint8_t kClasses[] = {220, 230};
    for (uint8_t combining : kClasses) {
        while (at < end && data[at].combining < combining)
            ++at;
        uint32_t past = at;
        while (past < end && data[past].combining == combining && isArabicModifier(data[past].codePoint))
            ++past;
        if (past == at)
            continue;
        otGlyphsMergeInput(&shape->glyphs, start, past);
        for (uint32_t i = at; i < past; ++i) {
            OtGlyph modifier = data[i];
            modifier.combining = combining == 220 ? kModifierBelow : kModifierAbove;
            for (uint32_t k = i; k > start; --k)
                data[k] = data[k - 1];
            data[start++] = modifier;
        }
        at = past;
    }
}

// Moves a meteg, or a mark below, before a sheva or hiriq that follows a patah or qamats.
void orderHebrewMarks(OtShape* shape, uint32_t start, uint32_t end) {
    OtGlyph* data = shape->glyphs.storage.data;
    for (uint32_t i = start + 2; i < end; ++i) {
        uint8_t a = data[i - 2].combining;
        uint8_t b = data[i - 1].combining;
        uint8_t c = data[i].combining;
        bool isVowel = a == orderingClass(0x5b7) || a == orderingClass(0x5b8);
        bool isBelow = b == orderingClass(0x5b0) || b == orderingClass(0x5b4);
        if (!isVowel || !isBelow || (c != orderingClass(0x5bd) && c != 220))
            continue;
        otGlyphsMergeInput(&shape->glyphs, i - 1, i + 1);
        OtGlyph moved = data[i];
        data[i] = data[i - 1];
        data[i - 1] = moved;
        return;
    }
}

// Sorts the marks of each base by class, those of a class in their order.
void orderMarks(OtShape* shape) {
    OtGlyph* data = shape->glyphs.storage.data;
    uint32_t count = shape->glyphs.end;
    bool hasJoiner = false;
    for (uint32_t i = 0; i < count; ++i) {
        data[i].combining = (data[i].traits & OtTrait_Mark) != 0 ? orderingClass(data[i].codePoint) : uint8_t(0);
        hasJoiner = hasJoiner || data[i].codePoint == kGraphemeJoiner;
    }
    for (uint32_t start = 0; start < count; ++start) {
        if (data[start].combining == 0)
            continue;
        uint32_t end = start + 1;
        while (end < count && data[end].combining != 0)
            ++end;
        if (end - start <= kMaxOrderedMarks) {
            for (uint32_t i = start + 1; i < end; ++i) {
                uint32_t to = i;
                while (to > start && data[to - 1].combining > data[i].combining)
                    --to;
                if (to == i)
                    continue;
                otGlyphsMergeInput(&shape->glyphs, to, i + 1);
                OtGlyph moved = data[i];
                for (uint32_t k = i; k > to; --k)
                    data[k] = data[k - 1];
                data[to] = moved;
            }
            if (shape->plan->rules == OtScriptRules_Arabic)
                orderArabicMarks(shape, start, end);
            if (shape->plan->rules == OtScriptRules_Hebrew)
                orderHebrewMarks(shape, start, end);
        }
        start = end;
    }
    // A grapheme joiner that kept no marks from being reordered means nothing to the font.
    for (uint32_t i = 1; hasJoiner && i + 1 < count; ++i) {
        bool isIdle = data[i + 1].combining == 0 || data[i - 1].combining <= data[i + 1].combining;
        if (data[i].codePoint == kGraphemeJoiner && isIdle)
            data[i].traits &= OtTraits(~OtTrait_Hidden);
    }
}

// Composes each mark that nothing blocks from its base with it, if the font has the composite.
void composeAll(OtShape* shape) {
    OtGlyphs& glyphs = shape->glyphs;
    OtGlyph* data = glyphs.storage.data;
    otGlyphsBegin(&glyphs);
    // The parts of a vowel sign stay apart in the scripts that reorder them.
    bool keepsSigns = otRulesAreSyllabic(shape->plan->rules) && shape->plan->rules != OtScriptRules_Myanmar;
    uint32_t base = 0;
    if (glyphs.end != 0)
        otGlyphsKeep(&glyphs, 1);
    while (glyphs.next < glyphs.end) {
        const OtGlyph& current = data[glyphs.next];
        uint32_t composite = 0;
        bool isOpen = base + 1 == glyphs.done || data[glyphs.done - 1].combining < current.combining;
        isOpen = isOpen && !(keepsSigns && (data[base].traits & OtTrait_Mark) != 0);
        if ((current.traits & OtTrait_Mark) != 0 && isOpen &&
                compose(shape, data[base].codePoint, current.codePoint, &composite) &&
                otFaceGlyph(shape->face, composite) != 0) {
            otGlyphsKeep(&glyphs, 1);
            otGlyphsMergeOutput(&glyphs, base, glyphs.done);
            --glyphs.done;
            otGlyphSetCharacter(&data[base], shape->face, composite);
            data[base].combining = orderingClass(composite);
            continue;
        }
        otGlyphsKeep(&glyphs, 1);
        if (data[glyphs.done - 1].combining == 0)
            base = glyphs.done - 1;
    }
    otGlyphsFinish(&glyphs);
}

} // namespace

void otShapeNormalize(OtShape* shape) {
    OtTraits needing = OtTrait_Normalizes;
    if (otRulesAreSyllabic(shape->plan->rules))
        needing |= OtTrait_Decomposes;
    if ((shape->traits & needing) == 0)
        return;
    // Without marks on a base there is nothing to order, and each character is in the parts that the font has.
    if (!decomposeAll(shape))
        return;
    orderMarks(shape);
    if (shape->plan->rules != OtScriptRules_Hangul)
        composeAll(shape);
}

} // namespace pr_impl
