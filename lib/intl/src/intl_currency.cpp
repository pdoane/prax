// Currencies, and the formats of amounts in them. A locale's currency data is what it changes of its parent's, read
// through the parents (kIntlDataParents).
//
// uts35 - https://www.unicode.org/reports/tr35/tr35-numbers.html#Currencies

#include "pr/intl_currency.h"
#include "intl/src/intl_currency.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/search.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/unicode.h"
#include "pr/utf8.h"

#include "intl/src/intl_currency_data.h"
#include "intl/src/intl_locale_data.h"
#include "intl/src/intl_number_format.h"

namespace pr_impl {

namespace {

// Returns the index of the currency `code`, or kIntlCurrencyCount if the data does not name it.
uint32_t currencyIndex(PrStringView code) {
    if (code.size != 3)
        return kIntlCurrencyCount;
    uint32_t at = partitionPoint(0, kIntlCurrencyCount, [&](uint32_t i) {
        return prStringCompare(PrStringView{kIntlCurrencyCodes[i], 3}, code) < 0;
    });
    return at < kIntlCurrencyCount && PrStringView{kIntlCurrencyCodes[at], 3} == code ? at : kIntlCurrencyCount;
}

// Returns the text of a field of a currency in a locale, read through its parents, or the null view if none has it.
PrStringView currencyText(uint16_t locale, uint32_t currency, IntlCurrencyField field) {
    if (currency >= kIntlCurrencyCount)
        return {};
    uint32_t key = currency << 4 | field;
    return intlLocaleText(kIntlCurrencyTable, locale, key);
}

// The field of a currency's name of Other.
constexpr IntlCurrencyField kOtherName =
    IntlCurrencyField(uint32_t(IntlCurrencyField_NameZero) + uint32_t(PrIntlPluralCategory_Other));

// Returns true if the code point at the start, or at the end, of `text` is a symbol (General_Category S), which sets a
// currency apart from a number by itself.
bool symbolAt(PrStringView text, bool atEnd) {
    if (text.size == 0)
        return true;
    size_t at = 0;
    if (atEnd) {
        at = text.size - 1;
        while (at > 0 && (uint8_t(text.data[at]) & 0xc0) == 0x80)
            --at;
    }
    uint32_t codePoint = 0;
    prWtf8Decode(text, at, &codePoint);
    PrUnicodeGeneralCategory category = prUnicodeGeneralCategory(codePoint);
    return category == PrUnicodeGeneralCategory_MathSymbol || category == PrUnicodeGeneralCategory_CurrencySymbol ||
        category == PrUnicodeGeneralCategory_ModifierSymbol || category == PrUnicodeGeneralCategory_OtherSymbol;
}

// The currency token of the affixes.
constexpr char kCurrencyToken = 5;

// Returns true if an affix of a pattern ends, or begins, with the currency, where it is next to the number.
bool currencyNextToNumber(PrStringView affix, bool prefix) {
    if (affix.size == 0)
        return false;
    return prefix ? affix.data[affix.size - 1] == kCurrencyToken : affix.data[0] == kCurrencyToken;
}

// Returns `pattern` with "{1}" replaced by `name`.
PrRawString withName(PrStringView pattern, PrStringView name) {
    PrTextBuffer out = {};
    size_t at = prStringFind(pattern, "{1}");
    if (at >= pattern.size) {
        prTextBufferAppend(&out, pattern);
    } else {
        prTextBufferAppend(&out, prStringSlice(pattern, 0, at));
        prTextBufferAppend(&out, name);
        prTextBufferAppend(&out, prStringFrom(pattern, at + 3));
    }
    return prTextBufferTake(&out);
}

} // namespace

PrStringView intlCurrencyName(uint16_t data, PrStringView code) {
    PrStringView name = currencyText(data, currencyIndex(code), IntlCurrencyField_Name);
    return name.size > 0 ? name : PrStringView{};
}

} // namespace pr_impl

using namespace pr_impl;

uint32_t prIntlCurrencyDigits(PrStringView code) {
    uint32_t index = currencyIndex(code);
    return index < kIntlCurrencyCount ? kIntlCurrencyDigits[index] : kIntlCurrencyDefaultDigits;
}

uint32_t prIntlCurrencyCount(void) {
    return kIntlCurrencyCount;
}

PrStringView prIntlCurrencyCode(uint32_t index) {
    PR_ASSERT(index < kIntlCurrencyCount);
    return PrStringView{kIntlCurrencyCodes[index], 3};
}

PrIntlNumberFormat* prIntlNumberFormatCreateCurrency(PrIntlLocale locale, const PrIntlNumberFormatOptions* options,
        const PrIntlCurrency* currency) {
    PrIntlNumberFormatOptions decimal = *options;
    decimal.style = PrIntlNumberStyle_Decimal;
    PrIntlNumberFormat* format = allocZeroed<PrIntlNumberFormat>();
    intlNumberFormatInit(format, locale, &decimal);
    uint16_t data = intlDataLocale(locale);
    PrStringView code{currency->code, 3};
    uint32_t index = currencyIndex(code);

    if (currency->display == PrIntlCurrencyDisplay_Name) {
        // A name agrees with the amount in plural, in the decimal pattern inside the locale's pattern of names.
        format->outerKind = PrIntlPartKind_Currency;
        PrStringView any = currencyText(data, index, IntlCurrencyField_Name);
        for (uint32_t c = 0; c < PrIntlPluralCategory_Count; ++c) {
            PrStringView name = currencyText(data, index, IntlCurrencyField(IntlCurrencyField_NameZero + c));
            if (name.data == nullptr)
                name = currencyText(data, index, kOtherName);
            if (name.data == nullptr)
                name = any.data != nullptr ? any : code;
            PrStringView pattern = intlNumberText(format->patterns->currencyNames[c]);
            if (pattern.size == 0)
                pattern = intlNumberText(format->patterns->currencyNames[PrIntlPluralCategory_Other]);
            if (pattern.size == 0)
                pattern = "{0} {1}";
            format->outer[c] = withName(pattern, name);
        }
        return format;
    }

    PrStringView text = code;
    if (currency->display != PrIntlCurrencyDisplay_Code) {
        PrStringView symbol = currencyText(data, index, IntlCurrencyField_Symbol);
        if (currency->display == PrIntlCurrencyDisplay_NarrowSymbol) {
            PrStringView narrow = currencyText(data, index, IntlCurrencyField_NarrowSymbol);
            if (narrow.data != nullptr)
                symbol = narrow;
        }
        if (symbol.data != nullptr)
            text = symbol;
    }
    format->currency = prRawStringCopy(text);

    bool accounting = currency->sign == PrIntlCurrencySign_Accounting;
    const IntlNumberPattern* standard = accounting ? &format->patterns->accounting : &format->patterns->currency;
    const IntlNumberPattern* alpha = accounting ? &format->patterns->accountingAlpha : &format->patterns->currencyAlpha;
    if (!standard->present)
        standard = &format->patterns->currency;
    bool compact = options->notation == PrIntlNotation_Compact;
    bool scientific = options->notation == PrIntlNotation_Scientific || options->notation == PrIntlNotation_Engineering;
    // The currency is next to the number where the pattern puts it there, and stands apart where its text next to the
    // number is a symbol. A compact amount's pattern names the currency itself.
    PrStringView prefix = intlNumberText(standard->prefix);
    PrStringView suffix = intlNumberText(standard->suffix);
    bool apartBefore = currencyNextToNumber(prefix, true) && !symbolAt(text, true);
    bool apartAfter = currencyNextToNumber(suffix, false) && !symbolAt(text, false);
    if (compact) {
        IntlNumberComponent set = IntlNumberComponent_CompactCurrency;
        if (apartBefore || apartAfter)
            set = IntlNumberComponent_CompactCurrencyAlpha;
        uint16_t component = intlNumberComponent(data, format->numbering, set);
        if (kIntlCompactSets[component].count == 0)
            component = intlNumberComponent(data, format->numbering, IntlNumberComponent_CompactCurrency);
        format->compact = &kIntlCompactSets[component];
        format->pattern = &format->patterns->decimal;
        return format;
    }
    if (scientific) {
        format->pattern = standard;
        return format;
    }
    if ((apartBefore || apartAfter) && alpha->present) {
        format->pattern = alpha;
    } else {
        format->pattern = standard;
        format->spaceAfterCurrency = apartBefore;
        format->spaceBeforeCurrency = apartAfter;
    }
    return format;
}
