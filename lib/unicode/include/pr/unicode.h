// Unicode character properties.
//
// tools/gen/gen_unicode.py takes the properties from the Unicode Character Database.

#pragma once

#include "pr/base.h"
#include "pr/locale.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Grapheme_Cluster_Break, of UAX #29.
enum {
    PrUnicodeGraphemeBreak_Other,
    PrUnicodeGraphemeBreak_CR,
    PrUnicodeGraphemeBreak_LF,
    PrUnicodeGraphemeBreak_Control,
    PrUnicodeGraphemeBreak_Extend,
    PrUnicodeGraphemeBreak_ZWJ,
    PrUnicodeGraphemeBreak_RegionalIndicator,
    PrUnicodeGraphemeBreak_Prepend,
    PrUnicodeGraphemeBreak_SpacingMark,
    PrUnicodeGraphemeBreak_L,
    PrUnicodeGraphemeBreak_V,
    PrUnicodeGraphemeBreak_T,
    PrUnicodeGraphemeBreak_LV,
    PrUnicodeGraphemeBreak_LVT,
};
typedef uint8_t PrUnicodeGraphemeBreak;

// Word_Break, of UAX #29.
enum {
    PrUnicodeWordBreak_Other,
    PrUnicodeWordBreak_CR,
    PrUnicodeWordBreak_LF,
    PrUnicodeWordBreak_Newline,
    PrUnicodeWordBreak_Extend,
    PrUnicodeWordBreak_ZWJ,
    PrUnicodeWordBreak_Format,
    PrUnicodeWordBreak_Katakana,
    PrUnicodeWordBreak_HebrewLetter,
    PrUnicodeWordBreak_ALetter,
    PrUnicodeWordBreak_SingleQuote,
    PrUnicodeWordBreak_DoubleQuote,
    PrUnicodeWordBreak_MidNumLet,
    PrUnicodeWordBreak_MidLetter,
    PrUnicodeWordBreak_MidNum,
    PrUnicodeWordBreak_Numeric,
    PrUnicodeWordBreak_ExtendNumLet,
    PrUnicodeWordBreak_RegionalIndicator,
    PrUnicodeWordBreak_WSegSpace,
};
typedef uint8_t PrUnicodeWordBreak;

// Sentence_Break, of UAX #29.
enum {
    PrUnicodeSentenceBreak_Other,
    PrUnicodeSentenceBreak_CR,
    PrUnicodeSentenceBreak_LF,
    PrUnicodeSentenceBreak_Extend,
    PrUnicodeSentenceBreak_Sep,
    PrUnicodeSentenceBreak_Format,
    PrUnicodeSentenceBreak_Sp,
    PrUnicodeSentenceBreak_Lower,
    PrUnicodeSentenceBreak_Upper,
    PrUnicodeSentenceBreak_OLetter,
    PrUnicodeSentenceBreak_Numeric,
    PrUnicodeSentenceBreak_ATerm,
    PrUnicodeSentenceBreak_STerm,
    PrUnicodeSentenceBreak_Close,
    PrUnicodeSentenceBreak_SContinue,
};
typedef uint8_t PrUnicodeSentenceBreak;

// Indic_Conjunct_Break.
enum {
    PrUnicodeIndicConjunctBreak_None,
    PrUnicodeIndicConjunctBreak_Linker,
    PrUnicodeIndicConjunctBreak_Consonant,
    PrUnicodeIndicConjunctBreak_Extend,
};
typedef uint8_t PrUnicodeIndicConjunctBreak;

// Binary properties of a code point, from the Unicode Character Database and UTS #51. Mark is a General_Category of
// Mark. Cased, Case_Ignorable and Soft_Dotted are the properties that the conditions of case mapping read. A renderer
// that does not support a default-ignorable code point shows nothing for it (The Unicode Standard, section 5.21).
// EastAsianWide is an East_Asian_Width of Wide or Fullwidth (UAX #11). A character grid gives such a character two
// cells. IdStart and IdContinue are ID_Start and ID_Continue, the code points that begin and continue an identifier
// (UAX #31).
enum {
    PrUnicodeFlag_Emoji = 1u << 0,
    PrUnicodeFlag_EmojiPresentation = 1u << 1,
    PrUnicodeFlag_EmojiModifier = 1u << 2,
    PrUnicodeFlag_EmojiModifierBase = 1u << 3,
    PrUnicodeFlag_EmojiComponent = 1u << 4,
    PrUnicodeFlag_ExtendedPictographic = 1u << 5,
    PrUnicodeFlag_Lowercase = 1u << 6,
    PrUnicodeFlag_Uppercase = 1u << 7,
    PrUnicodeFlag_DefaultIgnorable = 1u << 8,
    PrUnicodeFlag_Mark = 1u << 9,
    PrUnicodeFlag_Cased = 1u << 10,
    PrUnicodeFlag_CaseIgnorable = 1u << 11,
    PrUnicodeFlag_SoftDotted = 1u << 12,
    PrUnicodeFlag_VariationSelector = 1u << 13,
    PrUnicodeFlag_EastAsianWide = 1u << 14,
    PrUnicodeFlag_IdStart = 1u << 15,
    PrUnicodeFlag_IdContinue = 1u << 16,
    PrUnicodeFlag_CanonicalDecomposition = 1u << 17,    // NFD changes it (NFD_Quick_Check=No)
};
typedef uint32_t PrUnicodeFlags;

// Joining_Type: which sides of a character join, in a cursive script (The Unicode Standard, section 9.2).
enum {
    PrUnicodeJoiningType_NonJoining,
    PrUnicodeJoiningType_Right,          // joins the character before it, in logical order
    PrUnicodeJoiningType_Left,           // joins the character after it
    PrUnicodeJoiningType_Dual,           // both
    PrUnicodeJoiningType_JoinCausing,    // makes the characters beside it join, such as a tatweel or ZWJ
    PrUnicodeJoiningType_Transparent,    // skipped, such as a mark
};
typedef uint8_t PrUnicodeJoiningType;

// Vertical_Orientation, of UAX #50: how a character is set in vertical text by default.
enum {
    PrUnicodeVerticalOrientation_Upright,            // U: upright, as in horizontal text
    PrUnicodeVerticalOrientation_Rotated,            // R: turned a quarter clockwise, as in horizontal text
    PrUnicodeVerticalOrientation_TransformedUpright, // Tu: upright, with a vertical alternate if the font has one
    PrUnicodeVerticalOrientation_TransformedRotated, // Tr: a vertical alternate if the font has one, else turned as R
};
typedef uint8_t PrUnicodeVerticalOrientation;

// General_Category, by major class: letters, marks, numbers, punctuation, symbols, separators, and other code points.
// Each member's comment is the value's short name.
enum {
    PrUnicodeGeneralCategory_UppercaseLetter,        // Lu
    PrUnicodeGeneralCategory_LowercaseLetter,        // Ll
    PrUnicodeGeneralCategory_TitlecaseLetter,        // Lt
    PrUnicodeGeneralCategory_ModifierLetter,         // Lm
    PrUnicodeGeneralCategory_OtherLetter,            // Lo
    PrUnicodeGeneralCategory_NonspacingMark,         // Mn
    PrUnicodeGeneralCategory_SpacingMark,            // Mc
    PrUnicodeGeneralCategory_EnclosingMark,          // Me
    PrUnicodeGeneralCategory_DecimalNumber,          // Nd
    PrUnicodeGeneralCategory_LetterNumber,           // Nl
    PrUnicodeGeneralCategory_OtherNumber,            // No
    PrUnicodeGeneralCategory_ConnectorPunctuation,   // Pc
    PrUnicodeGeneralCategory_DashPunctuation,        // Pd
    PrUnicodeGeneralCategory_OpenPunctuation,        // Ps
    PrUnicodeGeneralCategory_ClosePunctuation,       // Pe
    PrUnicodeGeneralCategory_InitialPunctuation,     // Pi
    PrUnicodeGeneralCategory_FinalPunctuation,       // Pf
    PrUnicodeGeneralCategory_OtherPunctuation,       // Po
    PrUnicodeGeneralCategory_MathSymbol,             // Sm
    PrUnicodeGeneralCategory_CurrencySymbol,         // Sc
    PrUnicodeGeneralCategory_ModifierSymbol,         // Sk
    PrUnicodeGeneralCategory_OtherSymbol,            // So
    PrUnicodeGeneralCategory_SpaceSeparator,         // Zs
    PrUnicodeGeneralCategory_LineSeparator,          // Zl
    PrUnicodeGeneralCategory_ParagraphSeparator,     // Zp
    PrUnicodeGeneralCategory_Control,                // Cc
    PrUnicodeGeneralCategory_Format,                 // Cf
    PrUnicodeGeneralCategory_Surrogate,              // Cs
    PrUnicodeGeneralCategory_PrivateUse,             // Co
    PrUnicodeGeneralCategory_Unassigned,             // Cn
};
typedef uint8_t PrUnicodeGeneralCategory;

// Return the Grapheme_Cluster_Break, Word_Break, Sentence_Break, Indic_Conjunct_Break and binary properties of
// `codePoint`.
PrUnicodeGraphemeBreak prUnicodeGraphemeBreak(uint32_t codePoint);
PrUnicodeWordBreak prUnicodeWordBreak(uint32_t codePoint);
PrUnicodeSentenceBreak prUnicodeSentenceBreak(uint32_t codePoint);
PrUnicodeIndicConjunctBreak prUnicodeIndicConjunctBreak(uint32_t codePoint);
PrUnicodeFlags prUnicodeFlags(uint32_t codePoint);

// Returns the Script of `codePoint` by its ISO 15924 code: Common is Zyyy, Inherited is Zinh and Unknown is Zzzz.
PrScript prUnicodeScript(uint32_t codePoint);

// The most scripts in the Script_Extensions of a code point.
enum { kPrUnicodeMaxScriptExtensions = 32 };

// Writes the Script_Extensions of `codePoint` (UAX #24), the scripts that the character is used with, to `out`, and
// returns their count. If the database lists no extensions for a character, its extensions are its Script alone. An
// arrow therefore has only Common, and the Devanagari danda has every script that uses it.
uint32_t prUnicodeScriptExtensions(uint32_t codePoint, PrScript out[PR_NONNULL kPrUnicodeMaxScriptExtensions]);

// Returns the Joining_Type of `codePoint`.
PrUnicodeJoiningType prUnicodeJoiningType(uint32_t codePoint);

// Returns the Vertical_Orientation of `codePoint`.
PrUnicodeVerticalOrientation prUnicodeVerticalOrientation(uint32_t codePoint);

// Returns the Canonical_Combining_Class of `codePoint`, which is zero for a starter.
uint8_t prUnicodeCombiningClass(uint32_t codePoint);

// Returns the General_Category of `codePoint`. A code point past U+10FFFF is Unassigned.
PrUnicodeGeneralCategory prUnicodeGeneralCategory(uint32_t codePoint);

// Writes the unconditional full uppercase mapping of `codePoint` to `out`, and returns its length in code points. A
// code point with no mapping maps to itself.
uint32_t prUnicodeUppercase(uint32_t codePoint, uint32_t out[PR_NONNULL 3]);

// Writes the unconditional full lowercase mapping of `codePoint` to `out`, and returns its length in code points. A
// code point with no mapping maps to itself.
uint32_t prUnicodeLowercase(uint32_t codePoint, uint32_t out[PR_NONNULL 3]);

// Writes the unconditional full titlecase mapping of `codePoint` to `out`, and returns its length in code points. A
// code point with no mapping maps to itself.
uint32_t prUnicodeTitlecase(uint32_t codePoint, uint32_t out[PR_NONNULL 3]);

// The cases that text maps to (The Unicode Standard, section 3.13).
enum {
    PrUnicodeCase_Lower,
    PrUnicodeCase_Upper,
    PrUnicodeCase_Title,
};
typedef uint8_t PrUnicodeCase;

// The most code points that the case mapping of one code point gives.
enum { kPrUnicodeCaseMaxCodePoints = 3 };

// Writes the full case mapping to `target` of the code point at byte `at` of `text` to `out`, and returns its length in
// code points, which is zero if the mapping removes the code point. The mapping is the default case conversion with the
// conditional mappings of SpecialCasing.txt: Final_Sigma for every language, and the tailorings of `language` for
// Lithuanian, Turkish and Azerbaijani. The rest of `text` is the context that the conditions read. Titlecase maps only
// the code point itself; the caller decides which code point starts a word.
uint32_t prUnicodeMapCase(PrStringView text, size_t at, PrUnicodeCase target, PrLanguage language,
    uint32_t out[PR_NONNULL kPrUnicodeCaseMaxCodePoints]);

// Appends `text` to `out` with each of its code points mapped as prUnicodeMapCase maps it, the whole text its context.
// A lone surrogate maps to itself.
void prUnicodeAppendCase(PrStringView text, PrUnicodeCase target, PrLanguage language, PrTextBuffer* out);

// Writes the full case folding of `codePoint` to `out`, and returns its length in code points. The folding is the
// mappings of CaseFolding.txt with status C or F, without the Turkic mappings. A code point with no folding folds to
// itself. Two strings are equal without regard to case if their foldings are equal.
uint32_t prUnicodeFold(uint32_t codePoint, uint32_t out[PR_NONNULL 3]);

// Return the simple mappings of `codePoint`, each one code point: its uppercase in UnicodeData.txt, and its folding in
// CaseFolding.txt with status C or S. A code point with no mapping maps to itself.
uint32_t prUnicodeSimpleUppercase(uint32_t codePoint);
uint32_t prUnicodeSimpleFold(uint32_t codePoint);

// The code points whose simple folding (prUnicodeSimpleFold) is another code point, in order. Writes their count.
const uint32_t* prUnicodeSimpleFoldSources(uint32_t* count);

// Returns the next code point, in ascending order and back to the first, of those that share the simple case folding of
// `codePoint`, or `codePoint` itself if no other does. Following it from a code point until it returns there visits
// every code point equal to it without regard to case, as regular expressions compare them.
uint32_t prUnicodeCaseOrbitNext(uint32_t codePoint);

// Appends the full case folding (prUnicodeFold) of the UTF-8 `text` to `out`. Each maximal subpart of an ill-formed
// sequence, as prUtf8Decode reads it, folds to U+FFFD. No normalization is applied, so a decomposed character folds
// apart from its precomposed form.
void prUnicodeFoldText(PrStringView text, PrTextBuffer* out);

// Finds the first case-insensitive match in `text` that starts at or after byte `from`, for a needle whose folding
// (prUnicodeFoldText) is `folded`. Folding the needle once lets a caller search many texts for it. A match is the
// shortest run of whole code points, starting as early as possible, whose folding equals `folded`, so a code point that
// folds to several never matches in part: "Straße" holds "strasse" but not "stras". Both strings are WTF-8, and `text`
// is read as prUnicodeFoldText reads it, so an ill-formed sequence matches as U+FFFD. Writes the match's byte range to
// `*start` and `*end`, and returns true. Returns false if there is no match or `folded` is empty.
bool prUnicodeFindFold(PrStringView text, PrStringView folded, size_t from, size_t* start, size_t* end);

// Returns the full-width form of `codePoint`: the character whose <wide> compatibility decomposition is `codePoint`, or
// the <narrow> decomposition of a half-width form. A code point with no full-width form maps to itself.
uint32_t prUnicodeFullWidth(uint32_t codePoint);

// Returns the full-size form of a small kana, as named without SMALL. Any other code point maps to itself.
uint32_t prUnicodeFullSizeKana(uint32_t codePoint);

// The styles of the Mathematical Alphanumeric Symbols and the Arabic Mathematical Alphabetic Symbols, which MathML's
// mathvariant values name (mathml4/#presm_commatt).
enum {
    PrUnicodeMathVariant_Bold,
    PrUnicodeMathVariant_Italic,
    PrUnicodeMathVariant_BoldItalic,
    PrUnicodeMathVariant_Script,
    PrUnicodeMathVariant_BoldScript,
    PrUnicodeMathVariant_Fraktur,
    PrUnicodeMathVariant_DoubleStruck,
    PrUnicodeMathVariant_BoldFraktur,
    PrUnicodeMathVariant_SansSerif,
    PrUnicodeMathVariant_BoldSansSerif,
    PrUnicodeMathVariant_SansSerifItalic,
    PrUnicodeMathVariant_SansSerifBoldItalic,
    PrUnicodeMathVariant_Monospace,
    PrUnicodeMathVariant_Initial,
    PrUnicodeMathVariant_Tailed,
    PrUnicodeMathVariant_Looped,
    PrUnicodeMathVariant_Stretched,
    PrUnicodeMathVariant_Count,
};
typedef uint8_t PrUnicodeMathVariant;

// Returns the form of `codePoint` in the style `variant`, or `codePoint` itself if it has none. The form is the
// character whose <font> decomposition is `codePoint` and whose name gives that style. Letterlike symbols fill the
// holes of the alphabets, so italic h is U+210E PLANCK CONSTANT and script B is U+212C SCRIPT CAPITAL B
// (mathml-core/#new-text-transform-mappings).
uint32_t prUnicodeMathVariant(uint32_t codePoint, PrUnicodeMathVariant variant);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
