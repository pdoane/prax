// The pages of numbers: decimals and percents in each notation, currencies, units, and ranges of each.

#include "examples/intl_features/pages_numbers.h"

#include "pr/ascii.h"
#include "pr/count_of.h"
#include "pr/intl_currency.h"
#include "pr/intl_unit.h"
#include "pr/text_buffer.h"

#include "examples/intl_features/theme.h"

namespace intl_features {

namespace {

// Writes `text`, a number as ECMAScript reads a string, as `format` formats it, large, with its parts.
void formatNumber(UiBuilder& ui, PrLayoutNode parent, PrIntlNumberFormat* format, PrStringView text) {
    PrIntlNumber number = prIntlNumberFromString(text);
    PrIntlFormatted out = {};
    prIntlNumberFormatAppend(format, &number, &out);
    formatted(ui, parent, out, PartColors_ByKind);
    prIntlFormattedReset(&out);
    prIntlNumberReset(&number);
}

// Reads the currency that the model names into `*out`, its code in uppercase. Returns false if the code is not three
// letters.
bool currencyOf(const Features& f, PrIntlCurrency* out) {
    PrStringView code = f.currency;
    if (code.size != 3)
        return false;
    for (uint32_t i = 0; i < 3; ++i) {
        char c = code.data[i];
        if (!prAsciiIsLetter(c))
            return false;
        out->code[i] = prAsciiUpper(c);
    }
    out->display = PrIntlCurrencyDisplay(f.currencyDisplay);
    out->sign = PrIntlCurrencySign(f.currencySign);
    return true;
}

// Returns the options of an amount of `currency`: the Numbers page's numbering system, and the digits of the currency's
// minor unit (ECMA-402 #sec-currencydigits), with the number written whole, as a currency is.
PrIntlNumberFormatOptions currencyOptions(const Features& f, const PrIntlCurrency& currency) {
    PrIntlNumberFormatOptions options = prIntlNumberFormatOptionsDefault();
    options.numbering = numberOptions(f).numbering;
    uint8_t digits = uint8_t(prIntlCurrencyDigits(PrStringView{currency.code, 3}));
    options.digits.minimumFractionDigits = digits;
    options.digits.maximumFractionDigits = digits;
    return options;
}

PrIntlMeasureUnit measureOf(const Features& f) {
    return PrIntlMeasureUnit{
        .unit = PrIntlUnit(f.unit),
        .perUnit = PrIntlUnit(f.per ? f.perUnit : PrIntlUnit_None),
        .display = PrIntlUnitDisplay(f.unitDisplay),
    };
}

// Chips of the units, which set `*unit` to the one that is pressed.
void unitChips(UiBuilder& ui, PrLayoutNode parent, uint32_t* unit) {
    UiElement chips = ui.div(parent).flexRow().flexWrap().gap(6);
    for (uint32_t u = PrIntlUnit_None + 1; u < PrIntlUnit_Count; ++u) {
        if (chip(ui, chips, u, prIntlUnitName(PrIntlUnit(u)), *unit == u))
            *unit = u;
    }
}

} // namespace

void pageNumbers(Features& f, UiBuilder& ui, PrLayoutNode page) {
    UiElement input = section(ui, page, "Number");
    textField(ui, input, "number", "Number", f.number);
    note(ui, input, "The number is read exactly, as a decimal with all of its digits rather than the nearest double, "
        "so 0.1 is one tenth, and digits past a double's precision are kept.");

    UiElement options = section(ui, page, "Options");
    const PrStringView styles[] = {"Decimal", "Percent"};
    const PrStringView notations[] = {"Standard", "Scientific", "Engineering", "Compact"};
    const PrStringView compacts[] = {"Short", "Long"};
    const PrStringView signs[] = {"Auto", "Never", "Always", "Except zero", "Negative"};
    const PrStringView groupings[] = {"Auto", "Always", "Min 2", "Never"};
    segmented(ui, row(ui, options), styles, countOf(styles), &f.style);
    segmented(ui, row(ui, options), notations, countOf(notations), &f.notation);
    if (f.notation == PrIntlNotation_Compact)
        segmented(ui, row(ui, options), compacts, countOf(compacts), &f.compactDisplay);
    segmented(ui, row(ui, options), signs, countOf(signs), &f.signDisplay);
    segmented(ui, row(ui, options), groupings, countOf(groupings), &f.grouping);

    UiElement result = section(ui, page, "Formatted");
    PrIntlNumberFormatOptions chosen = numberOptions(f);
    PrIntlNumberFormat* format = prIntlNumberFormatCreate(f.locale, &chosen);
    formatNumber(ui, result, format, f.number);
    fact(ui, result, "Numbering system", prNumberingSystemType(prIntlNumberFormatOptions(format)->numbering));
    prIntlNumberFormatDestroy(format);
    note(ui, result, "A -u-nu keyword chooses the digits, as ar-EG-u-nu-latn writes Western digits in Egyptian "
        "Arabic's patterns.");

    UiElement each = section(ui, page, "Each notation");
    for (uint32_t n = 0; n < countOf(notations); ++n) {
        Features other = f;
        other.notation = n;
        PrIntlNumberFormatOptions o = numberOptions(other);
        PrIntlNumberFormat* notation = prIntlNumberFormatCreate(f.locale, &o);
        PrIntlNumber number = prIntlNumberFromString(f.number);
        PrIntlFormatted out = {};
        prIntlNumberFormatAppend(notation, &number, &out);
        fact(ui, each, notations[n], prTextBufferView(&out.text));
        prIntlFormattedReset(&out);
        prIntlNumberReset(&number);
        prIntlNumberFormatDestroy(notation);
    }
}

void pageCurrency(Features& f, UiBuilder& ui, PrLayoutNode page) {
    UiElement input = section(ui, page, "Amount");
    UiElement fields = row(ui, input);
    textField(ui, fields, "number", "Amount", f.number);
    textField(ui, fields, "currency", "Currency (ISO 4217)", f.currency);
    const PrStringView displays[] = {"Code", "Symbol", "Narrow symbol", "Name"};
    const PrStringView signs[] = {"Standard", "Accounting"};
    segmented(ui, row(ui, input), displays, countOf(displays), &f.currencyDisplay);
    segmented(ui, row(ui, input), signs, countOf(signs), &f.currencySign);

    UiElement result = section(ui, page, "Formatted");
    PrIntlCurrency currency = {};
    if (!currencyOf(f, &currency)) {
        note(ui, result, "A currency is named by its ISO 4217 code: three letters, as EUR or JPY.");
        return;
    }
    PrIntlNumberFormatOptions options = currencyOptions(f, currency);
    PrIntlNumberFormat* amounts = prIntlNumberFormatCreateCurrency(f.locale, &options, &currency);
    formatNumber(ui, result, amounts, f.number);
    prIntlNumberFormatDestroy(amounts);
    String digits = format("{}", options.digits.maximumFractionDigits);
    fact(ui, result, "Minor unit digits", digits);
    note(ui, result, "A symbol is the locale's: the US dollar is $ in en-US and US$ in en-CA. A narrow symbol drops "
        "what tells it apart, and a name agrees with the amount in plural.");
}

void pageUnits(Features& f, UiBuilder& ui, PrLayoutNode page) {
    UiElement input = section(ui, page, "Measure");
    textField(ui, input, "number", "Number", f.number);
    const PrStringView displays[] = {"Short", "Narrow", "Long"};
    segmented(ui, row(ui, input), displays, countOf(displays), &f.unitDisplay);

    UiElement units = section(ui, page, "Unit");
    unitChips(ui, units, &f.unit);
    check(ui, units, "Per another unit", &f.per);
    if (f.per)
        unitChips(ui, units, &f.perUnit);

    UiElement result = section(ui, page, "Formatted");
    PrIntlNumberFormatOptions options = numberOptions(f);
    options.style = PrIntlNumberStyle_Decimal;
    PrIntlMeasureUnit measure = measureOf(f);
    PrIntlNumberFormat* format = prIntlNumberFormatCreateUnit(f.locale, &options, &measure);
    formatNumber(ui, result, format, f.number);
    prIntlNumberFormatDestroy(format);
    note(ui, result, "These are the units that ECMA-402 sanctions. A unit per another takes CLDR's name of the pair "
        "where it has one, as kilometers per hour, and else composes the two.");
}

void pageRanges(Features& f, UiBuilder& ui, PrLayoutNode page) {
    UiElement input = section(ui, page, "Range");
    UiElement fields = row(ui, input);
    textField(ui, fields, "range-start", "Start", f.rangeStart);
    textField(ui, fields, "range-end", "End", f.rangeEnd);
    const PrStringView kinds[] = {"Decimal", "Currency", "Unit"};
    segmented(ui, row(ui, input), kinds, countOf(kinds), &f.rangeKind);

    UiElement result = section(ui, page, "Formatted");
    PrIntlNumberFormat* format = nullptr;
    PrIntlCurrency currency = {};
    PrIntlNumberFormatOptions options = numberOptions(f);
    if (f.rangeKind == 1 && currencyOf(f, &currency)) {
        options = currencyOptions(f, currency);
        format = prIntlNumberFormatCreateCurrency(f.locale, &options, &currency);
    } else if (f.rangeKind == 2) {
        options.style = PrIntlNumberStyle_Decimal;
        PrIntlMeasureUnit measure = measureOf(f);
        format = prIntlNumberFormatCreateUnit(f.locale, &options, &measure);
    } else {
        format = prIntlNumberFormatCreate(f.locale, &options);
    }
    PrIntlNumber start = prIntlNumberFromString(f.rangeStart);
    PrIntlNumber end = prIntlNumberFromString(f.rangeEnd);
    if (start.kind == PrIntlNumberKind_Nan || end.kind == PrIntlNumberKind_Nan) {
        note(ui, result, "Neither end of a range may be NaN.");
    } else {
        PrIntlFormatted out = {};
        prIntlNumberFormatAppendRange(format, &start, &end, &out);
        formatted(ui, result, out, PartColors_BySource);
        prIntlFormattedReset(&out);
    }
    prIntlNumberReset(&start);
    prIntlNumberReset(&end);
    prIntlNumberFormatDestroy(format);
    note(ui, result, "The ends share what they would repeat: a currency or a unit that both write alike is written "
        "once. Ends that format alike are one number, approximately. The currency and the unit are the "
        "Currency and Units pages' choices, with the Numbers page's options.");
}

} // namespace intl_features
