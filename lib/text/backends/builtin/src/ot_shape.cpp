#include "text/backends/builtin/src/ot_shape.h"

#include "pr/sort.h"
#include "pr/unicode.h"
#include "pr/unicode_grapheme.h"
#include "pr/utf8.h"

namespace pr_impl {

namespace {

// The end of a feature's range that means the end of the run.
constexpr uint32_t kFeatureWhole = 0xffffffffu;

// The work that shaping may do on lookups, and the glyphs that it may make, for each character of a run, and for a
// short run.
constexpr uint32_t kBudgetPerCharacter = 1024;
constexpr uint32_t kGlyphsPerCharacter = 64;
constexpr uint32_t kMinBudget = 16384;
constexpr uint32_t kMaxBudget = 0x3fffffff;

// Returns the direction that the glyphs of a run are shaped in: that of its script, whose lookups and joining expect
// it.
PrTextDirection shapingDirection(const PrTextRun* run) {
    if (run->axis == PrTextAxis_Vertical)
        return PrTextDirection_Ltr;
    switch (run->script) {
        // Scripts that are written in either direction.
        case PrScript_Hung:
        case PrScript_Ital:
        case PrScript_Runr:
        case PrScript_Tfng:
            return run->direction;
        default:
            break;
    }
    if (prScriptDirection(run->script) != PrScriptDirection_RightToLeft)
        return PrTextDirection_Ltr;
    if (run->direction == PrTextDirection_Rtl)
        return PrTextDirection_Rtl;
    // The numbers of a right-to-left script are written left to right.
    bool hasNumber = false;
    for (size_t at = 0; at < run->text.size;) {
        uint32_t codePoint = 0;
        at += prWtf8Decode(run->text, at, &codePoint);
        PrUnicodeGeneralCategory category = prUnicodeGeneralCategory(codePoint);
        if (category <= PrUnicodeGeneralCategory_OtherLetter)
            return PrTextDirection_Rtl;
        hasNumber = hasNumber || category == PrUnicodeGeneralCategory_DecimalNumber ||
            (codePoint >= 0x1f1e6 && codePoint <= 0x1f1ff);
    }
    return hasNumber ? PrTextDirection_Ltr : PrTextDirection_Rtl;
}

// Reads the characters of the run into its glyphs.
void readCharacters(OtShape* shape) {
    PrStringView text = shape->run->text;
    // No character takes less than a byte.
    shape->glyphs.storage.resize(uint32_t(text.size));
    OtGlyph* out = shape->glyphs.storage.data;
    uint32_t count = 0;
    OtTraits traits = 0;
    uint32_t mask = shape->plan->wholeMask;
    uint8_t form = shape->plan->rules == OtScriptRules_Hangul ? uint8_t(OtJamo_None) : uint8_t(OtForm_None);
    for (size_t at = 0; at < text.size;) {
        uint32_t codePoint = 0;
        uint32_t length = prWtf8Decode(text, at, &codePoint);
        OtCharacter character = otFaceCharacter(shape->face, codePoint);
        traits |= character.traits;
        out[count++] = OtGlyph{
            .codePoint = codePoint,
            .cluster = uint32_t(at),
            .mask = mask,
            .id = character.glyph,
            .traits = character.traits,
            .form = form,
        };
        at += length;
    }
    shape->glyphs.end = count;
    shape->traits = traits;
}

// Puts the grapheme clusters of the run in the opposite order, each in its own. A sign that is written before the
// characters that it goes with, as a sign of a number or a verse is, trades places with them.
void reverseGraphemes(OtShape* shape) {
    PrStringView text = shape->run->text;
    OtGlyph* data = shape->glyphs.storage.data;
    uint32_t start = 0;
    for (size_t at = 0; at < text.size;) {
        at = prUnicodeGraphemeNext(text, at);
        uint32_t end = start;
        while (end + 1 < shape->glyphs.end && (data[end + 1].traits & OtTrait_Mark) == 0 &&
                prUnicodeGraphemeBreak(data[end].codePoint) == PrUnicodeGraphemeBreak_Prepend)
            start = ++end;
        while (end < shape->glyphs.end && data[end].cluster < at)
            ++end;
        for (uint32_t i = start; i < end; ++i)
            data[i].cluster = data[start].cluster;
        reverseItems(Span<OtGlyph>(data + start, end - start));
        start = end;
    }
    reverseItems(Span<OtGlyph>(data, shape->glyphs.end));
}

} // namespace

void otShapeOpen(OtShape* shape, OtFace* face, OtFont* font, const PrTextRun* run) {
    shape->face = face;
    shape->font = font;
    shape->run = run;
    shape->isVertical = run->axis == PrTextAxis_Vertical;
    shape->direction = shapingDirection(run);
    shape->isReversed = !shape->isVertical && shape->direction != run->direction;
    shape->features.clear();
    for (uint32_t i = 0; i < run->featureCount; ++i) {
        const PrTextFeature& feature = run->features[i];
        bool isWhole = feature.start == 0 && feature.end == kFeatureWhole;
        shape->features.push(OtFeature{.tag = feature.tag, .value = feature.value, .isWhole = isWhole});
    }
    OtPlanKey key{
        .script = run->script,
        .locale = run->locale,
        .direction = run->direction,
        .axis = run->axis,
        .features = shape->features.data,
        .featureCount = shape->features.count,
    };
    shape->plan = otFontPlan(font, face, key);
    shape->glyphs.done = 0;
    shape->glyphs.next = 0;
    shape->ligatureCount = 0;
    shape->random = 1;
    shape->hasAttachments = false;
    shape->hasDeleted = false;
    shape->hasStretch = false;
    readCharacters(shape);
    if (shape->isReversed)
        reverseGraphemes(shape);
    uint64_t budget = uint64_t(shape->glyphs.end) * kBudgetPerCharacter;
    budget = budget < kMinBudget ? kMinBudget : budget;
    shape->budget = int32_t(budget < kMaxBudget ? budget : kMaxBudget);
    uint64_t maxGlyphs = uint64_t(shape->glyphs.end) * kGlyphsPerCharacter;
    maxGlyphs = maxGlyphs < kMinBudget ? kMinBudget : maxGlyphs;
    shape->maxGlyphs = uint32_t(maxGlyphs < kMaxBudget ? maxGlyphs : kMaxBudget);
}

void otShapeReadGlyphs(OtShape* shape, OtGlyph* glyphs, uint32_t count) {
    OtPlan* plan = shape->plan;
    bool hasClasses = shape->face->glyphClasses.size != 0;
    uint64_t lookups = 0;
    for (uint32_t i = 0; i < count; ++i) {
        OtGlyph& glyph = glyphs[i];
        const OtPlanGlyph& known = otPlanGlyph(plan, shape->font, shape->face, glyph.id);
        glyph.lookups = known.lookups[OtLayout_Substitution];
        lookups |= glyph.lookups;
        // The glyphs of a font that puts them in no classes are bases, or marks if their characters are.
        constexpr OtTraits kMark = OtTrait_NonspacingMark;
        bool isMark = (glyph.traits & (kMark | OtTrait_Ignorable)) == kMark;
        OtGlyphFlags fallback = isMark ? OtGlyphFlag_Mark : OtGlyphFlag_Base;
        glyph.flags = hasClasses ? known.flags : fallback;
    }
    shape->lookups |= lookups;
}

} // namespace pr_impl
