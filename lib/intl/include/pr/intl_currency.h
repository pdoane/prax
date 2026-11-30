// Currencies formatted for a locale (ECMA-402 #sec-setnumberformatunitoptions): a number in the locale's currency
// pattern, with the currency's code, its symbol, its narrow symbol or its name, as CLDR gives them.
//
// ECMA-402 - https://tc39.es/ecma402/
// uts35 - https://www.unicode.org/reports/tr35/tr35-numbers.html#Currencies

#pragma once

#include "pr/base.h"
#include "pr/intl.h"
#include "pr/intl_number.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// How a currency is written: by its ISO 4217 code, its symbol, its symbol without the region that tells it apart (such
// as $ for CA$), or its name, which agrees with the number in plural.
enum {
    PrIntlCurrencyDisplay_Code,
    PrIntlCurrencyDisplay_Symbol,
    PrIntlCurrencyDisplay_NarrowSymbol,
    PrIntlCurrencyDisplay_Name,
};
typedef uint8_t PrIntlCurrencyDisplay;

// How a negative amount is written: with a minus sign, or as accounting writes it, such as in parentheses.
enum {
    PrIntlCurrencySign_Standard,
    PrIntlCurrencySign_Accounting,
};
typedef uint8_t PrIntlCurrencySign;

// A currency that amounts are formatted in.
typedef struct PrIntlCurrency {
    char code[3];                       // the ISO 4217 code, three uppercase letters
    PrIntlCurrencyDisplay display;
    PrIntlCurrencySign sign;
} PrIntlCurrency;

// Returns the number of digits of the minor unit of the currency `code`, three uppercase letters, by CLDR's currency
// data: 2 for a currency that it does not name (ECMA-402 #sec-currencydigits).
uint32_t prIntlCurrencyDigits(PrStringView code);

// Returns the number of currencies that CLDR's data names, and the code of each, three uppercase letters, sorted.
uint32_t prIntlCurrencyCount(void);
PrStringView prIntlCurrencyCode(uint32_t index);

// Creates a format of amounts in `currency`, which `options` round and write, in the locale's currency patterns
// (prIntlNumberFormatCreate). Their style is ignored: an amount is a decimal.
PrIntlNumberFormat* prIntlNumberFormatCreateCurrency(PrIntlLocale locale, const PrIntlNumberFormatOptions* options,
    const PrIntlCurrency* currency);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
