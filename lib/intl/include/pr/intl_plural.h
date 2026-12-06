// Plural rules (ECMA-402 #pluralrules-objects): the category of a number in a locale, by CLDR's rules (UTS #35,
// "Language Plural Rules"), for counting things or for ordering them.
//
// ECMA-402 - https://tc39.es/ecma402/
// uts35 - https://www.unicode.org/reports/tr35/tr35-numbers.html#Language_Plural_Rules

#pragma once

#include "pr/base.h"
#include "pr/intl.h"
#include "pr/intl_number.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The plural categories, in the order that resolvedOptions lists them.
enum {
    PrIntlPluralCategory_Zero,
    PrIntlPluralCategory_One,
    PrIntlPluralCategory_Two,
    PrIntlPluralCategory_Few,
    PrIntlPluralCategory_Many,
    PrIntlPluralCategory_Other,
    PrIntlPluralCategory_Count,
};
typedef uint8_t PrIntlPluralCategory;

// Whether a number counts things or orders them.
enum {
    PrIntlPluralType_Cardinal,
    PrIntlPluralType_Ordinal,
};
typedef uint8_t PrIntlPluralType;

// Returns the name of a category, as select returns it, such as "few".
PrStringView prIntlPluralCategoryName(PrIntlPluralCategory category);

// Writes to `out`, up to `capacity`, the categories that the locale's rules of `type` can select, in order, and returns
// how many there are. Every locale's rules can select Other.
uint32_t prIntlPluralCategories(PrIntlLocale locale, PrIntlPluralType type, PrIntlPluralCategory* PR_NULLABLE out,
    uint32_t capacity);

// Returns the category of the number written `digits` with the compact exponent `exponent` (ECMA-402
// #sec-pluralruleselect). The digits are ASCII, with `.` as the decimal separator and no sign, as prIntlNumberRound
// writes them, and the rules read the number's operands from them, such as the fraction digits of `1.50`.
PrIntlPluralCategory prIntlPluralSelect(PrIntlLocale locale, PrIntlPluralType type, PrStringView digits, int32_t exponent);

// A locale's plural rules of a type, for numbers that a number format's options round and notate, and the storage that
// its selections reuse. One thread selects with it at a time.
typedef struct PrIntlPluralRules PrIntlPluralRules;

// Creates the plural rules of `locale` and `type`, for numbers as `options` round and notate them.
PrIntlPluralRules* prIntlPluralRulesCreate(PrIntlLocale locale, PrIntlPluralType type, const PrIntlNumberFormatOptions* options);

// Destroys plural rules.
void prIntlPluralRulesDestroy(PrIntlPluralRules* PR_NULLABLE rules);

// Returns the category of `number` as the rules select it once their options round it, in their notation (ECMA-402
// #sec-resolveplural). A number that is not finite is Other.
PrIntlPluralCategory prIntlPluralRulesSelect(PrIntlPluralRules* rules, const PrIntlNumber* number);

// Returns the category of `value` as prIntlPluralRulesSelect returns that of its exact value, prIntlNumberFromDouble's.
PrIntlPluralCategory prIntlPluralRulesSelectDouble(PrIntlPluralRules* rules, double value);

// Returns the category of a range from a number of the category `start` to one of `end` (ECMA-402
// #sec-pluralruleselectrange), by the locale's plural ranges.
PrIntlPluralCategory prIntlPluralSelectRange(PrIntlLocale locale, PrIntlPluralCategory start, PrIntlPluralCategory end);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
