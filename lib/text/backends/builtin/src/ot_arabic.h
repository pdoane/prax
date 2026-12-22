// The forms of Arabic letters for a font that has them only as characters.
//
// Unicode has a character for each form of a letter, for the encodings that came before shaping (Arabic Presentation
// Forms A and B). A font without lookups for the forms may still have glyphs for these, as many monospaced and older
// fonts do. The lookups that a font would have for them are made here, as the bytes of the font's own would be.

#pragma once

#include "pr/base.h"
#include "pr/raw_array.h"

#include "text/backends/builtin/src/ot_face.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The lookups, by the forms that they are for: the isolated, final, initial and medial forms, and then the ligatures.
enum {
    OtArabicLookup_Isolated,
    OtArabicLookup_Final,
    OtArabicLookup_Initial,
    OtArabicLookup_Medial,
    OtArabicLookup_LamAlef,
    OtArabicLookup_Shadda,
    OtArabicLookup_Count = kOtArabicLookupCount,
};
typedef uint8_t OtArabicLookup;

// Returns the lookup, made on its first use, which has no subtables if the font has none of its forms.
OtLookup* otFaceArabicLookup(OtFace* face, OtArabicLookup lookup);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
