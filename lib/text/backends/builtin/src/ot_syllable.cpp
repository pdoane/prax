#include "text/backends/builtin/src/ot_syllable.h"

#include "pr/search.h"
#include "pr/sort.h"

#include "text/backends/builtin/src/ot_indic.h"
#include "text/backends/builtin/src/ot_khmer.h"
#include "text/backends/builtin/src/ot_myanmar.h"
#include "text/backends/builtin/src/ot_universal.h"

namespace pr_impl {

namespace {

// The most characters of a syllable. The rest of a longer one are syllables of their own.
constexpr uint32_t kMaxCharacters = 127;

constexpr uint32_t kDottedCircle = 0x25cc;

const OtGrammar& grammarOf(OtScriptRules rules) {
    switch (rules) {
        case OtScriptRules_Indic:
            return kOtIndicGrammar;
        case OtScriptRules_Khmer:
            return kOtKhmerGrammar;
        case OtScriptRules_Myanmar:
            return kOtMyanmarGrammar;
        default:
            return kOtUniversalGrammar;
    }
}

// Returns true if the grammar does not see the glyph `at`: a joiner of graphemes, or a non-joiner that a mark follows,
// which only the font's lookups read. The grammars but the universal one see every glyph.
bool isUnseen(const OtGlyphs& glyphs, uint32_t at) {
    const OtGlyph* data = glyphs.storage.data;
    if (data[at].category == OtUniversal_CGJ)
        return true;
    if (data[at].category != OtUniversal_ZWNJ)
        return false;
    uint32_t following = at + 1;
    while (following < glyphs.end && data[following].category == OtUniversal_CGJ)
        ++following;
    return following < glyphs.end && (data[following].traits & OtTrait_Mark) != 0;
}

// Gives the glyphs of each syllable its number and its kind. A syllable is the longest that the grammar has at its
// start.
void findSyllables(OtShape* shape) {
    const OtGrammar& grammar = grammarOf(shape->plan->rules);
    bool isUniversal = shape->plan->rules == OtScriptRules_Universal;
    OtGlyphs& glyphs = shape->glyphs;
    OtGlyph* data = glyphs.storage.data;
    uint32_t number = 1;
    uint32_t start = 0;
    while (isUniversal && start < glyphs.end && isUnseen(glyphs, start))
        data[start++].syllable = OtSyllable_None;
    while (start < glyphs.end) {
        uint32_t limit = glyphs.end - start < kMaxCharacters ? glyphs.end : start + kMaxCharacters;
        uint32_t end = start + 1;
        OtSyllable kind = OtSyllable_Other;
        uint32_t state = 1;
        for (uint32_t i = start; i < limit; ++i) {
            if (isUniversal && isUnseen(glyphs, i))
                continue;
            state = grammar.next[state * grammar.classCount + data[i].category];
            if (state == 0)
                break;
            if (grammar.accepts[state] != OtSyllable_None) {
                end = i + 1;
                kind = grammar.accepts[state];
            }
        }
        while (isUniversal && end < glyphs.end && isUnseen(glyphs, end))
            ++end;
        for (; start < end; ++start)
            data[start].syllable = uint8_t(number << 4 | kind);
        number = number == 15 ? 1 : number + 1;
    }
}

// Puts a dotted circle in each syllable that lacks a base, in its place: at the start, but after a repha of the class
// `repha`. A font without the circle leaves the syllable as it is.
void insertCircles(OtShape* shape, uint8_t circle, uint8_t repha) {
    OtGlyphs& glyphs = shape->glyphs;
    bool hasBroken = false;
    for (uint32_t i = 0; i < glyphs.end && !hasBroken; ++i)
        hasBroken = otSyllableKind(glyphs.storage.data[i]) == OtSyllable_Broken;
    if (!hasBroken || otFaceGlyph(shape->face, kDottedCircle) == 0)
        return;
    otGlyphsBegin(&glyphs);
    uint8_t last = 0;
    while (glyphs.next < glyphs.end) {
        const OtGlyph current = glyphs.storage.data[glyphs.next];
        if (current.syllable == last || otSyllableKind(current) != OtSyllable_Broken) {
            last = current.syllable;
            otGlyphsKeep(&glyphs, 1);
            continue;
        }
        last = current.syllable;
        while (glyphs.next < glyphs.end && glyphs.storage.data[glyphs.next].syllable == last &&
                glyphs.storage.data[glyphs.next].category == repha)
            otGlyphsKeep(&glyphs, 1);
        OtGlyph added{
            .cluster = current.cluster,
            .mask = current.mask,
            .form = OtForm_None,
            .category = circle,
            .place = OtPlace_End,
            .syllable = last,
        };
        otGlyphSetCharacter(&added, shape->face, kDottedCircle);
        otShapeReadGlyphs(shape, &added, 1);
        otGlyphsReserve(&glyphs, 1);
        glyphs.storage.data[glyphs.done++] = added;
    }
    otGlyphsFinish(&glyphs);
}

// Returns how many characters before a dotted circle the sequence at the next glyph has that needs one, or zero.
uint32_t invalidLength(const OtGlyphs& glyphs) {
    const OtGlyph* data = glyphs.storage.data + glyphs.next;
    // Each sequence has a mark after its first character.
    if (glyphs.remaining() < 2 || (data[1].traits & OtTrait_Mark) == 0)
        return 0;
    uint32_t first = partitionPoint(0, kOtInvalidSequenceCount,
        [&](uint32_t i) { return kOtInvalidSequences[i].first < data[0].codePoint; });
    for (uint32_t i = first; i < kOtInvalidSequenceCount; ++i) {
        const OtInvalidSequence& sequence = kOtInvalidSequences[i];
        if (sequence.first != data[0].codePoint)
            break;
        if (sequence.middle == 0 && sequence.last == data[1].codePoint)
            return 1;
        if (sequence.middle == data[1].codePoint && glyphs.remaining() > 2 && sequence.last == data[2].codePoint)
            return 2;
    }
    return 0;
}

using ReorderFn = void (*)(OtShape* shape, uint32_t start, uint32_t end);

// Reorders each syllable that has an order.
void reorderAll(OtShape* shape, ReorderFn reorderFn) {
    const OtGlyphs& glyphs = shape->glyphs;
    for (uint32_t start = 0; start < glyphs.end;) {
        uint32_t end = otSyllableEnd(glyphs, start);
        OtSyllable kind = otSyllableKind(glyphs.storage.data[start]);
        if ((kind == OtSyllable_Syllable || kind == OtSyllable_Broken) && end - start <= kOtMaxSyllable)
            reorderFn(shape, start, end);
        start = end;
    }
    shape->starts.isValid = false;
}

void reorder(OtShape* shape) {
    // No class of a repha, for the rules whose rephas are sequences of letters.
    constexpr uint8_t kNone = 0xff;
    switch (shape->plan->rules) {
        case OtScriptRules_Universal:
            insertCircles(shape, OtUniversal_B, OtUniversal_R);
            reorderAll(shape, otUniversalReorder);
            break;
        case OtScriptRules_Indic:
            otIndicPlaceConsonants(shape);
            insertCircles(shape, OtAksara_DottedCircle, OtAksara_Repha);
            reorderAll(shape, otIndicReorder);
            break;
        case OtScriptRules_Khmer:
            insertCircles(shape, OtAksara_DottedCircle, kNone);
            reorderAll(shape, otKhmerReorder);
            break;
        default:
            insertCircles(shape, OtAksara_DottedCircle, kNone);
            reorderAll(shape, otMyanmarReorder);
            break;
    }
}

} // namespace

void otSyllablesSeparate(OtShape* shape) {
    OtGlyphs& glyphs = shape->glyphs;
    if (otFaceGlyph(shape->face, kDottedCircle) == 0)
        return;
    otGlyphsBegin(&glyphs);
    while (glyphs.next < glyphs.end) {
        uint32_t length = invalidLength(glyphs);
        if (length == 0) {
            otGlyphsKeep(&glyphs, 1);
            continue;
        }
        otGlyphsKeep(&glyphs, length);
        OtGlyph circle = glyphs.storage.data[glyphs.next];
        otGlyphSetCharacter(&circle, shape->face, kDottedCircle);
        shape->traits |= circle.traits;
        otGlyphsReserve(&glyphs, 1);
        glyphs.storage.data[glyphs.done++] = circle;
        otGlyphsKeep(&glyphs, 1);
    }
    otGlyphsFinish(&glyphs);
}

void otSyllablesOpen(OtShape* shape) {
    OtGlyph* data = shape->glyphs.storage.data;
    uint32_t count = shape->glyphs.end;
    if (shape->plan->rules == OtScriptRules_Universal) {
        for (uint32_t i = 0; i < count; ++i)
            data[i].category = otUniversalClass(data[i].codePoint);
        findSyllables(shape);
        otUniversalSelectForms(shape);
        return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t known = otAksaraClass(data[i].codePoint);
        data[i].category = uint8_t(known);
        data[i].place = uint8_t(known >> 8);
    }
    findSyllables(shape);
}

void otSyllablesPause(OtShape* shape, OtPause pause) {
    switch (pause) {
        case OtPause_Forget:
        case OtPause_Repha:
            if (pause == OtPause_Repha)
                otUniversalFindRephas(shape);
            for (uint32_t i = 0; i < shape->glyphs.end; ++i)
                shape->glyphs.storage.data[i].flags &= OtGlyphFlags(~OtGlyphFlag_Substituted);
            break;
        case OtPause_Prebase:
            otUniversalFindPrebases(shape);
            break;
        case OtPause_Reorder:
            reorder(shape);
            break;
        default:
            reorderAll(shape, otIndicReorderFinal);
            break;
    }
}

void otMoveGlyph(OtGlyph* glyphs, uint32_t from, uint32_t to) {
    OtGlyph moved = glyphs[from];
    for (; from < to; ++from)
        glyphs[from] = glyphs[from + 1];
    for (; from > to; --from)
        glyphs[from] = glyphs[from - 1];
    glyphs[to] = moved;
}

void otReverseSigns(OtGlyph* glyphs, uint32_t first, uint32_t end, uint64_t signs) {
    reverseItems(Span<OtGlyph>(glyphs + first, end - first));
    // Each sign now ends the glyphs that belong to it.
    for (uint32_t i = first; i < end; ++i) {
        if (!otIsOf(glyphs[i], signs))
            continue;
        reverseItems(Span<OtGlyph>(glyphs + first, i + 1 - first));
        first = i + 1;
    }
}

} // namespace pr_impl
