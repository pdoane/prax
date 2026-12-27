// What the scripts need beyond the lookups of the font: the characters that they are shaped as, and the features that
// each takes for its place in its word or syllable.

#include "text/backends/builtin/src/ot_script.h"

#include "pr/font.h"
#include "pr/unicode.h"
#include "pr/unicode_bidi.h"
#include "pr/utf8.h"

#include "text/backends/builtin/src/ot_syllable.h"

namespace pr_impl {

namespace {

bool isIn(uint32_t codePoint, uint32_t first, uint32_t last) {
    return codePoint - first <= last - first;
}

constexpr uint32_t kDottedCircle = 0x25cc;

// ---------------------------------------------------------------------------------------------------------------------
// Hangul

// The jamo that compose to syllables (section 3.12 of the Unicode Standard).
constexpr uint32_t kSyllableFirst = 0xac00;
constexpr uint32_t kSyllableLast = 0xd7a3;
constexpr uint32_t kLeadingFirst = 0x1100;
constexpr uint32_t kVowelFirst = 0x1161;
constexpr uint32_t kTrailingBase = 0x11a7;
constexpr uint32_t kVowelCount = 21;
constexpr uint32_t kTrailingCount = 28;

// The jamo of each place in a syllable, those of old Hangul included.
bool isLeading(uint32_t codePoint) {
    return isIn(codePoint, 0x1100, 0x115f) || isIn(codePoint, 0xa960, 0xa97c);
}

bool isVowel(uint32_t codePoint) {
    return isIn(codePoint, 0x1160, 0x11a7) || isIn(codePoint, 0xd7b0, 0xd7c6);
}

bool isTrailing(uint32_t codePoint) {
    return isIn(codePoint, 0x11a8, 0x11ff) || isIn(codePoint, 0xd7cb, 0xd7fb);
}

bool isTone(uint32_t codePoint) {
    return codePoint == 0x302e || codePoint == 0x302f;
}

// Returns the syllable of the jamo, or zero if they compose to none. `trailing` is zero for none.
uint32_t composeSyllable(uint32_t leading, uint32_t vowel, uint32_t trailing) {
    if (!isIn(leading, kLeadingFirst, kLeadingFirst + 18) || !isIn(vowel, kVowelFirst, kVowelFirst + kVowelCount - 1))
        return 0;
    if (trailing != 0 && !isIn(trailing, kTrailingBase + 1, kTrailingBase + kTrailingCount - 1))
        return 0;
    uint32_t index = (leading - kLeadingFirst) * kVowelCount + (vowel - kVowelFirst);
    return kSyllableFirst + index * kTrailingCount + (trailing != 0 ? trailing - kTrailingBase : 0);
}

// Outputs a tone mark, which is written to the left of its syllable, before the syllable that ends the output from
// `start` on. A font may instead draw the mark over the syllable, with no width. Without a syllable, it goes on a
// dotted circle.
void outputTone(OtShape* shape, uint32_t start, bool hasSyllable) {
    OtGlyphs& glyphs = shape->glyphs;
    OtGlyph tone = glyphs.storage.data[glyphs.next];
    bool hasWidth = tone.id == 0 || prFontGlyphAdvance(shape->font->font, tone.id, 0) != 0;
    if (hasSyllable) {
        otGlyphsKeep(&glyphs, 1);
        if (!hasWidth)
            return;
        otGlyphsMergeOutput(&glyphs, start, glyphs.done);
        OtGlyph* data = glyphs.storage.data;
        tone = data[glyphs.done - 1];
        for (uint32_t i = glyphs.done - 1; i > start; --i)
            data[i] = data[i - 1];
        data[start] = tone;
        return;
    }
    if (otFaceGlyph(shape->face, kDottedCircle) == 0) {
        otGlyphsKeep(&glyphs, 1);
        return;
    }
    OtGlyph circle = tone;
    otGlyphSetCharacter(&circle, shape->face, kDottedCircle);
    ++glyphs.next;
    otGlyphsReserve(&glyphs, 2);
    glyphs.storage.data[glyphs.done++] = hasWidth ? tone : circle;
    glyphs.storage.data[glyphs.done++] = hasWidth ? circle : tone;
}

// Composes the jamo of each syllable that the font has a glyph for, and decomposes a syllable that it lacks, or that a
// trailing jamo of old Hangul follows, into jamo. The jamo take the features of their places.
void prepareHangul(OtShape* shape) {
    OtGlyphs& glyphs = shape->glyphs;
    OtFace* face = shape->face;
    otGlyphsBegin(&glyphs);
    // The start of the last syllable in the output, which ends the output if `hasSyllable`.
    uint32_t start = 0;
    bool hasSyllable = false;
    while (glyphs.next < glyphs.end) {
        const OtGlyph* data = glyphs.storage.data;
        uint32_t codePoint = data[glyphs.next].codePoint;
        if (isTone(codePoint)) {
            outputTone(shape, start, hasSyllable);
            hasSyllable = false;
            continue;
        }
        start = glyphs.done;
        hasSyllable = false;
        uint32_t remaining = glyphs.remaining();
        uint32_t second = remaining > 1 ? data[glyphs.next + 1].codePoint : 0;
        uint32_t third = remaining > 2 ? data[glyphs.next + 2].codePoint : 0;

        // The jamo of the syllable, and the characters that spell it.
        uint32_t jamo[OtJamo_Count] = {};
        uint32_t taken = 0;
        bool isWhole = false;
        if (isLeading(codePoint) && isVowel(second)) {
            jamo[OtJamo_Leading] = codePoint;
            jamo[OtJamo_Vowel] = second;
            jamo[OtJamo_Trailing] = isTrailing(third) ? third : 0;
            taken = jamo[OtJamo_Trailing] != 0 ? 3 : 2;
        } else if (isIn(codePoint, kSyllableFirst, kSyllableLast)) {
            uint32_t index = codePoint - kSyllableFirst;
            uint32_t trailing = index % kTrailingCount;
            jamo[OtJamo_Leading] = kLeadingFirst + index / (kVowelCount * kTrailingCount);
            jamo[OtJamo_Vowel] = kVowelFirst + index / kTrailingCount % kVowelCount;
            jamo[OtJamo_Trailing] = trailing != 0 ? kTrailingBase + trailing : 0;
            taken = 1;
            if (trailing == 0 && isTrailing(second)) {
                jamo[OtJamo_Trailing] = second;
                taken = 2;
            }
            isWhole = true;
        } else {
            otGlyphsKeep(&glyphs, 1);
            continue;
        }
        uint32_t syllable = composeSyllable(jamo[OtJamo_Leading], jamo[OtJamo_Vowel], jamo[OtJamo_Trailing]);
        if (syllable != 0 && otFaceGlyph(face, syllable) != 0) {
            otGlyphsMergeInput(&glyphs, glyphs.next, glyphs.next + taken);
            otGlyphSetCharacter(&glyphs.storage.data[glyphs.next], face, syllable);
            otGlyphsKeep(&glyphs, 1);
            glyphs.next += taken - 1;
            hasSyllable = true;
            continue;
        }
        // The syllable as it was given is better than jamo that the font lacks.
        bool hasJamo = true;
        for (uint32_t part : jamo)
            hasJamo = hasJamo && (part == 0 || otFaceGlyph(face, part) != 0);
        if (isWhole && !hasJamo) {
            hasSyllable = data[glyphs.next].id != 0;
            otGlyphsKeep(&glyphs, 1);
            continue;
        }
        // Each jamo keeps the cluster of the character that it is from.
        OtGlyph sources[OtJamo_Count];
        for (uint32_t i = 0; i < OtJamo_Count; ++i) {
            uint32_t from = isWhole ? (i == OtJamo_Trailing ? taken - 1 : 0) : i;
            sources[i] = glyphs.storage.data[glyphs.next + (from < taken ? from : 0)];
        }
        glyphs.next += taken;
        otGlyphsReserve(&glyphs, OtJamo_Count);
        for (OtJamo i = 0; i < OtJamo_Count; ++i) {
            if (jamo[i] == 0)
                continue;
            OtGlyph part = sources[i];
            otGlyphSetCharacter(&part, face, jamo[i]);
            part.form = i;
            glyphs.storage.data[glyphs.done++] = part;
        }
        hasSyllable = true;
    }
    otGlyphsFinish(&glyphs);
}

// ---------------------------------------------------------------------------------------------------------------------
// Thai and Lao

// Splits the vowel am into its two parts, the nikhahit and the aa. The nikhahit is a mark above the consonant, and goes
// before the other marks above it. The characters of Lao are those of Thai with 0x80 added.
void prepareThai(OtShape* shape) {
    OtGlyphs& glyphs = shape->glyphs;
    auto isAbove = [](uint32_t codePoint) {
        uint32_t thai = codePoint & ~0x80u;
        return isIn(thai, 0xe34, 0xe37) || isIn(thai, 0xe47, 0xe4e) || thai == 0xe31 || thai == 0xe3b;
    };
    otGlyphsBegin(&glyphs);
    while (glyphs.next < glyphs.end) {
        OtGlyph source = glyphs.storage.data[glyphs.next];
        if ((source.codePoint & ~0x80u) != 0xe33) {
            otGlyphsKeep(&glyphs, 1);
            continue;
        }
        ++glyphs.next;
        otGlyphsReserve(&glyphs, 2);
        OtGlyph* data = glyphs.storage.data;
        OtGlyph nikhahit = source;
        OtGlyph aa = source;
        otGlyphSetCharacter(&nikhahit, shape->face, source.codePoint + 0x1a);
        otGlyphSetCharacter(&aa, shape->face, source.codePoint - 1);
        shape->traits |= nikhahit.traits | aa.traits;
        uint32_t start = glyphs.done;
        while (start > 0 && isAbove(data[start - 1].codePoint))
            --start;
        for (uint32_t i = glyphs.done; i > start; --i)
            data[i] = data[i - 1];
        data[start] = nikhahit;
        data[glyphs.done + 1] = aa;
        bool hasMoved = start != glyphs.done;
        glyphs.done += 2;
        if (hasMoved)
            otGlyphsMergeOutput(&glyphs, start, glyphs.done);
    }
    otGlyphsFinish(&glyphs);
}

// ---------------------------------------------------------------------------------------------------------------------
// Direction

// Returns the form of a character for vertical text, from the blocks of compatibility forms, or the character itself.
uint32_t verticalForm(uint32_t codePoint) {
    struct Form {
        uint16_t codePoint;
        uint16_t vertical;
    };
    static const Form kForms[] = {
        {0x2013, 0xfe32}, {0x2014, 0xfe31}, {0x2025, 0xfe30}, {0x2026, 0xfe19}, {0x3001, 0xfe11}, {0x3002, 0xfe12},
        {0x3008, 0xfe3f}, {0x3009, 0xfe40}, {0x300a, 0xfe3d}, {0x300b, 0xfe3e}, {0x300c, 0xfe41}, {0x300d, 0xfe42},
        {0x300e, 0xfe43}, {0x300f, 0xfe44}, {0x3010, 0xfe3b}, {0x3011, 0xfe3c}, {0x3014, 0xfe39}, {0x3015, 0xfe3a},
        {0x3016, 0xfe17}, {0x3017, 0xfe18}, {0xfe4f, 0xfe34}, {0xff01, 0xfe15}, {0xff08, 0xfe35}, {0xff09, 0xfe36},
        {0xff0c, 0xfe10}, {0xff1a, 0xfe13}, {0xff1b, 0xfe14}, {0xff1f, 0xfe16}, {0xff3b, 0xfe47}, {0xff3d, 0xfe48},
        {0xff3f, 0xfe33}, {0xff5b, 0xfe37}, {0xff5d, 0xfe38},
    };
    for (const Form& form : kForms) {
        if (form.codePoint == codePoint)
            return form.vertical;
    }
    return codePoint;
}

// Replaces each character that text of the run's direction shows another for, if the font has the other. A font can
// mirror by a feature instead, which every character without a mirror image in Unicode takes.
void orientCharacters(OtShape* shape) {
    OtGlyph* data = shape->glyphs.storage.data;
    bool isMirrored = shape->run->direction == PrTextDirection_Rtl && !shape->isVertical;
    bool isTurned = shape->isVertical && !shape->plan->hasVerticalForms;
    bool mayMirror = isMirrored && ((shape->traits & OtTrait_Mirrors) != 0 || shape->plan->mirroredMask != 0);
    if (!mayMirror && !isTurned)
        return;
    for (uint32_t i = 0; i < shape->glyphs.end; ++i) {
        uint32_t codePoint = data[i].codePoint;
        uint32_t oriented = codePoint;
        if (isTurned)
            oriented = verticalForm(codePoint);
        else if ((data[i].traits & OtTrait_Mirrors) != 0)
            oriented = prUnicodeBidiMirror(codePoint);
        if (oriented != codePoint && otFaceGlyph(shape->face, oriented) != 0)
            otGlyphSetCharacter(&data[i], shape->face, oriented);
        else if (isMirrored)
            data[i].mask |= shape->plan->mirroredMask;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Cursive joining

// How a letter joins its neighbors. The last two are groups of Syriac letters with rules of their own.
enum {
    Joining_None,
    Joining_Left,           // to the letter after it
    Joining_Right,          // to the letter before it
    Joining_Dual,
    Joining_Alaph,
    Joining_DalathRish,
    Joining_Count,
    Joining_Transparent = Joining_Count,
};
typedef uint8_t Joining;

Joining joiningOf(uint32_t codePoint) {
    if (codePoint == 0x710)
        return Joining_Alaph;
    if (codePoint == 0x715 || codePoint == 0x716 || codePoint == 0x72a || codePoint == 0x72f)
        return Joining_DalathRish;
    switch (prUnicodeJoiningType(codePoint)) {
        case PrUnicodeJoiningType_Left:
            return Joining_Left;
        case PrUnicodeJoiningType_Right:
            return Joining_Right;
        case PrUnicodeJoiningType_Dual:
        case PrUnicodeJoiningType_JoinCausing:
            return Joining_Dual;
        case PrUnicodeJoiningType_Transparent:
            return Joining_Transparent;
        default:
            return Joining_None;
    }
}

// What the letters so far leave for the next one.
enum {
    JoiningState_Apart,             // the last letter does not join the next
    JoiningState_ApartRight,        // nor does it, and it is one that an alaph changes its form after
    JoiningState_Isolated,          // it joins the next, and nothing before it
    JoiningState_Final,             // it joins the next, and the one before it
    JoiningState_AlaphFinal,        // it is an alaph, in its final form
    JoiningState_AlaphOther,        // it is an alaph in another final form
    JoiningState_AfterDalath,       // it is a dalath or a rish
    JoiningState_Count,
};
typedef uint8_t JoiningState;

// The forms that a letter gives the one before it, or None to leave it as it is, and takes itself.
struct JoiningStep {
    OtForm before;
    OtForm own;
    JoiningState next;
};

// The steps by state and by how the letter joins, from the rules of the Arabic and Syriac shaping specifications.
constexpr JoiningStep kJoiningSteps[JoiningState_Count][Joining_Count] = {
    {
        {OtForm_None, OtForm_None, JoiningState_Apart},
        {OtForm_None, OtForm_Isolated, JoiningState_Isolated},
        {OtForm_None, OtForm_Isolated, JoiningState_ApartRight},
        {OtForm_None, OtForm_Isolated, JoiningState_Isolated},
        {OtForm_None, OtForm_Isolated, JoiningState_ApartRight},
        {OtForm_None, OtForm_Isolated, JoiningState_AfterDalath},
    },
    {
        {OtForm_None, OtForm_None, JoiningState_Apart},
        {OtForm_None, OtForm_Isolated, JoiningState_Isolated},
        {OtForm_None, OtForm_Isolated, JoiningState_ApartRight},
        {OtForm_None, OtForm_Isolated, JoiningState_Isolated},
        {OtForm_None, OtForm_Final2, JoiningState_AlaphOther},
        {OtForm_None, OtForm_Isolated, JoiningState_AfterDalath},
    },
    {
        {OtForm_None, OtForm_None, JoiningState_Apart},
        {OtForm_None, OtForm_Isolated, JoiningState_Isolated},
        {OtForm_Initial, OtForm_Final, JoiningState_ApartRight},
        {OtForm_Initial, OtForm_Final, JoiningState_Final},
        {OtForm_Initial, OtForm_Final, JoiningState_AlaphFinal},
        {OtForm_Initial, OtForm_Final, JoiningState_AfterDalath},
    },
    {
        {OtForm_None, OtForm_None, JoiningState_Apart},
        {OtForm_None, OtForm_Isolated, JoiningState_Isolated},
        {OtForm_Medial, OtForm_Final, JoiningState_ApartRight},
        {OtForm_Medial, OtForm_Final, JoiningState_Final},
        {OtForm_Medial, OtForm_Final, JoiningState_AlaphFinal},
        {OtForm_Medial, OtForm_Final, JoiningState_AfterDalath},
    },
    {
        {OtForm_None, OtForm_None, JoiningState_Apart},
        {OtForm_None, OtForm_Isolated, JoiningState_Isolated},
        {OtForm_Medial2, OtForm_Isolated, JoiningState_ApartRight},
        {OtForm_Medial2, OtForm_Isolated, JoiningState_Isolated},
        {OtForm_Medial2, OtForm_Final2, JoiningState_AlaphOther},
        {OtForm_Medial2, OtForm_Isolated, JoiningState_AfterDalath},
    },
    {
        {OtForm_None, OtForm_None, JoiningState_Apart},
        {OtForm_None, OtForm_Isolated, JoiningState_Isolated},
        {OtForm_Isolated, OtForm_Isolated, JoiningState_ApartRight},
        {OtForm_Isolated, OtForm_Isolated, JoiningState_Isolated},
        {OtForm_Isolated, OtForm_Final2, JoiningState_AlaphOther},
        {OtForm_Isolated, OtForm_Isolated, JoiningState_AfterDalath},
    },
    {
        {OtForm_None, OtForm_None, JoiningState_Apart},
        {OtForm_None, OtForm_Isolated, JoiningState_Isolated},
        {OtForm_None, OtForm_Isolated, JoiningState_ApartRight},
        {OtForm_None, OtForm_Isolated, JoiningState_Isolated},
        {OtForm_None, OtForm_Final3, JoiningState_AlaphOther},
        {OtForm_None, OtForm_Isolated, JoiningState_AfterDalath},
    },
};

// Returns how the nearest letter of the context beside the run joins, passing over the transparent characters: that
// before the run, or that after it.
Joining contextJoining(PrStringView text, bool isBefore) {
    size_t at = isBefore ? text.size : 0;
    for (uint32_t n = 0; n < kOtMaxContext && (isBefore ? at > 0 : at < text.size); ++n) {
        if (isBefore) {
            --at;
            while (at > 0 && (uint8_t(text.data[at]) & 0xc0) == 0x80)
                --at;
        }
        uint32_t codePoint = 0;
        uint32_t length = prWtf8Decode(text, at, &codePoint);
        if (!isBefore)
            at += length;
        Joining joining = joiningOf(codePoint);
        if (joining != Joining_Transparent)
            return joining;
    }
    return Joining_Transparent;
}

// Finds the form of each letter from the letters beside it, those of the context included.
void joinLetters(OtShape* shape) {
    OtGlyph* data = shape->glyphs.storage.data;
    // A run against the direction of its script has its context the other way around.
    PrStringView before = shape->isReversed ? shape->run->after : shape->run->before;
    PrStringView after = shape->isReversed ? shape->run->before : shape->run->after;
    JoiningState state = JoiningState_Apart;
    Joining joining = contextJoining(before, !shape->isReversed);
    if (joining != Joining_Transparent)
        state = kJoiningSteps[state][joining].next;
    uint32_t last = UINT32_MAX;
    for (uint32_t i = 0; i < shape->glyphs.end; ++i) {
        data[i].form = OtForm_None;
        joining = joiningOf(data[i].codePoint);
        if (joining == Joining_Transparent)
            continue;
        const JoiningStep& step = kJoiningSteps[state][joining];
        if (step.before != OtForm_None && last != UINT32_MAX)
            data[last].form = step.before;
        data[i].form = step.own;
        state = step.next;
        last = i;
    }
    joining = contextJoining(after, shape->isReversed);
    if (joining != Joining_Transparent && last != UINT32_MAX && kJoiningSteps[state][joining].before != OtForm_None)
        data[last].form = kJoiningSteps[state][joining].before;
}

// Gives each of the selectors that choose a variant of a Mongolian letter the form of its letter.
void joinSelectors(OtShape* shape) {
    OtGlyph* data = shape->glyphs.storage.data;
    for (uint32_t i = 1; i < shape->glyphs.end; ++i) {
        if (isIn(data[i].codePoint, 0x180b, 0x180d) || data[i].codePoint == 0x180f)
            data[i].form = data[i - 1].form;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Features of a part of the run

// Gives the digits around each fraction slash the features of a fraction.
void selectFractions(OtShape* shape) {
    const OtPlan* plan = shape->plan;
    if (plan->fractionMask == 0 && (plan->numeratorMask == 0 || plan->denominatorMask == 0))
        return;
    OtGlyph* data = shape->glyphs.storage.data;
    uint32_t count = shape->glyphs.end;
    bool isForward = shape->direction == PrTextDirection_Ltr;
    uint32_t beforeMask = plan->fractionMask | (isForward ? plan->numeratorMask : plan->denominatorMask);
    uint32_t afterMask = plan->fractionMask | (isForward ? plan->denominatorMask : plan->numeratorMask);
    for (uint32_t i = 0; i < count; ++i) {
        if ((data[i].traits & OtTrait_FractionSlash) == 0)
            continue;
        uint32_t start = i;
        while (start > 0 && (data[start - 1].traits & OtTrait_Digit) != 0)
            --start;
        uint32_t end = i + 1;
        while (end < count && (data[end].traits & OtTrait_Digit) != 0)
            ++end;
        if (start == i || end == i + 1)
            continue;
        for (uint32_t k = start; k < i; ++k)
            data[k].mask |= beforeMask;
        data[i].mask |= plan->fractionMask;
        for (uint32_t k = i + 1; k < end; ++k)
            data[k].mask |= afterMask;
        i = end - 1;
    }
}

} // namespace

void otShapePrepare(OtShape* shape) {
    if (shape->plan->rules == OtScriptRules_Hangul)
        prepareHangul(shape);
    else if (shape->plan->rules == OtScriptRules_Thai)
        prepareThai(shape);
    else if (shape->plan->rules == OtScriptRules_Universal || shape->plan->rules == OtScriptRules_Indic)
        otSyllablesSeparate(shape);
    orientCharacters(shape);
}

void otShapeSelectForms(OtShape* shape) {
    const OtPlan* plan = shape->plan;
    OtGlyph* data = shape->glyphs.storage.data;
    uint32_t count = shape->glyphs.end;
    if ((shape->traits & OtTrait_FractionSlash) != 0)
        selectFractions(shape);
    if (plan->isCursive) {
        joinLetters(shape);
        if (plan->key.script == PrScript_Mong)
            joinSelectors(shape);
        for (uint32_t i = 0; i < count; ++i)
            data[i].mask |= plan->formMasks[data[i].form];
    } else if (plan->rules == OtScriptRules_Hangul) {
        for (uint32_t i = 0; i < count; ++i) {
            data[i].mask |= plan->jamoMasks[data[i].form];
            // Contextual alternates of Hangul are of whole syllables. Fonts put their lookups for jamo there too.
            uint32_t codePoint = data[i].codePoint;
            if (isLeading(codePoint) || isVowel(codePoint) || isTrailing(codePoint))
                data[i].mask &= ~plan->contextualMask;
        }
    }
    if (otRulesAreSyllabic(plan->rules))
        otSyllablesOpen(shape);
    for (uint32_t i = 0; i < shape->run->featureCount; ++i) {
        const PrTextFeature& feature = shape->run->features[i];
        const OtFeatureBits& bits = plan->bits.data[i];
        for (uint32_t k = 0; bits.mask != 0 && k < count; ++k) {
            if (data[k].cluster >= feature.start && data[k].cluster < feature.end)
                data[k].mask = (data[k].mask & ~bits.mask) | (feature.value << bits.shift & bits.mask);
        }
    }
}

} // namespace pr_impl
