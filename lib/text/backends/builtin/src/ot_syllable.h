// The syllables of the scripts whose glyphs are reordered: finding them, and moving their glyphs from the order of the
// text to the order that the script is drawn in, between the lookups of GSUB that make the forms of the letters.
//
// The rules of each family of scripts follow its specification (ot_syllable_data.h), in a source of their own
// (ot_universal.h, ot_indic.h, ot_khmer.h, ot_myanmar.h). Fonts depend on details that the specifications leave out,
// which are those of HarfBuzz here.

#pragma once

#include "pr/base.h"

#include "text/backends/builtin/src/ot_shape.h"
#include "text/backends/builtin/src/ot_syllable_data.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Puts a dotted circle before a character that would make a letter look like another, if the run's script has such
// sequences.
void otSyllablesSeparate(OtShape* shape);

// Finds the syllables of the run, and gives their glyphs their classes, and the features that their order in the text
// decides.
void otSyllablesOpen(OtShape* shape);

// Does what a pause in the lookups of the plan is for.
void otSyllablesPause(OtShape* shape, OtPause pause);

// The most glyphs of a syllable that is reordered. One from any language is far shorter, so the limit only bounds the
// work on a text that is no language, or a font that adds glyphs without end.
constexpr uint32_t kOtMaxSyllable = 254;

// ---------------------------------------------------------------------------------------------------------------------
// What the families of scripts share

// Returns the end of the syllable that starts at `start`.
inline uint32_t otSyllableEnd(const OtGlyphs& glyphs, uint32_t start) {
    const OtGlyph* data = glyphs.storage.data;
    uint32_t end = start + 1;
    while (end < glyphs.end && data[end].syllable == data[start].syllable)
        ++end;
    return end;
}

// Returns what the grammar found the syllable of the glyph to be.
inline OtSyllable otSyllableKind(const OtGlyph& glyph) {
    return glyph.syllable & 0xf;
}

// The bit of a class in a set of them.
constexpr uint64_t otClassBit(uint8_t category) {
    return uint64_t(1) << category;
}

// Returns true if the class of the glyph is in the set.
inline bool otIsOf(const OtGlyph& glyph, uint64_t classes) {
    return (classes >> glyph.category & 1) != 0;
}

// Returns true if the class of the glyph is in the set, and the glyph is not a ligature, whose class is that of its
// first part alone.
inline bool otIsWholly(const OtGlyph& glyph, uint64_t classes) {
    return (glyph.flags & OtGlyphFlag_Ligated) == 0 && otIsOf(glyph, classes);
}

// Returns true if the last substitution to change how many glyphs there are made the glyph a ligature.
inline bool otIsFormedLigature(const OtGlyph& glyph) {
    return (glyph.flags & (OtGlyphFlag_Ligated | OtGlyphFlag_Multiplied)) == OtGlyphFlag_Ligated;
}

// Moves the glyph `from` to `to`, and those between them by one.
void otMoveGlyph(OtGlyph* glyphs, uint32_t from, uint32_t to);

// Reverses the glyphs [first, end), a sequence of vowel signs each with the glyphs that belong to it after it, by the
// sign. `signs` is the set of the classes of the signs.
void otReverseSigns(OtGlyph* glyphs, uint32_t first, uint32_t end, uint64_t signs);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
