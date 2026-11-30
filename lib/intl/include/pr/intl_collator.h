// Strings compared in a locale's order: the Unicode Collation Algorithm (UTS #10) with CLDR's root collation and the
// locale's tailoring of it, and the settings of UTS #35's collations.
//
// UTS #10 - https://www.unicode.org/reports/tr10/
// uts35 - https://www.unicode.org/reports/tr35/tr35-collation.html

#pragma once

#include "pr/base.h"
#include "pr/intl.h"
#include "pr/locale_preferences.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The levels of differences that a comparison weighs (UTS #35, "Setting Options", strength): base letters; accents;
// case and variants; the punctuation that a shifted alternate ignores at the levels above; and, past every level, the
// strings' code points in NFD.
enum {
    PrIntlCollationStrength_Primary,
    PrIntlCollationStrength_Secondary,
    PrIntlCollationStrength_Tertiary,
    PrIntlCollationStrength_Quaternary,
    PrIntlCollationStrength_Identical,
};
typedef uint8_t PrIntlCollationStrength;

// How variable characters, spaces and punctuation, are weighed (UTS #35, alternate): as the collation says, as any
// other character, or shifted to the quaternary level and ignored at the levels above it.
enum {
    PrIntlCollationAlternate_Default,
    PrIntlCollationAlternate_NonIgnorable,
    PrIntlCollationAlternate_Shifted,
};
typedef uint8_t PrIntlCollationAlternate;

// How strings are compared. The collation is one of the locale's (prIntlLocaleCollations), Search for the locale's
// order of searching, or None for its standard order. The alternate, the case first (Upper, Lower or Off) and whether
// the collation is numeric (On or Off) are the collation's own for Default and None. A case level weighs case after the
// primary level, and before the others, if the options or the collation ask for one; a numeric collation compares a run
// of decimal digits as its number.
typedef struct PrIntlCollatorOptions {
    PrCollation collation;
    PrIntlCollationStrength strength;
    PrIntlCollationAlternate alternate;
    PrCaseFirst caseFirst;
    PrCollationNumeric numeric;
    bool caseLevel;
} PrIntlCollatorOptions;

// Returns the options of a collation's defaults: the tertiary strength, and the collation's alternate and case first.
PrIntlCollatorOptions prIntlCollatorOptionsDefault(void);

// A collator: a locale's order of strings, with its options, and the buffers that its comparisons reuse. Its order is
// fixed when it is created, and one thread compares with it at a time.
typedef struct PrIntlCollator PrIntlCollator;

// Creates a collator of `locale`, as `options` say.
PrIntlCollator* prIntlCollatorCreate(PrIntlLocale locale, const PrIntlCollatorOptions* options);

// Destroys a collator.
void prIntlCollatorDestroy(PrIntlCollator* PR_NULLABLE collator);

// Returns a collator's locale, and its options, those that they leave to its collation resolved to the collation's.
PrIntlLocale prIntlCollatorLocale(const PrIntlCollator* collator);
const PrIntlCollatorOptions* prIntlCollatorOptions(const PrIntlCollator* collator);

// Returns -1, 0 or 1 as `a` orders before `b`, with it, or after it. Strings that are canonically equivalent compare
// equal.
int prIntlCollatorCompare(PrIntlCollator* collator, PrStringView a, PrStringView b);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
