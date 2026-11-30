// The Intl binding's number services, Intl.NumberFormat and Intl.PluralRules, and the toLocaleString methods of Number
// and BigInt that format with them. Each object holds its resolved options, and formats through lib/intl.
//
// ECMA-402 - https://tc39.es/ecma402/

#include "intl/js/src/intl_js_number.h"

#include "pr/alloc.h"
#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/intl.h"
#include "pr/intl_currency.h"
#include "pr/intl_number.h"
#include "pr/intl_plural.h"
#include "pr/intl_unit.h"
#include "pr/locale_id.h"
#include "pr/locale_preferences.h"
#include "pr/memory.h"
#include "pr/raw_string.h"
#include "pr/text_buffer.h"

namespace pr_impl {

namespace {

constexpr const char* kStyles[] = {"decimal", "percent", "currency", "unit"};
constexpr const char* kCurrencyDisplays[] = {"code", "symbol", "narrowSymbol", "name"};
constexpr const char* kCurrencySigns[] = {"standard", "accounting"};
constexpr const char* kUnitDisplays[] = {"short", "narrow", "long"};
constexpr const char* kNotations[] = {"standard", "scientific", "engineering", "compact"};
constexpr const char* kCompactDisplays[] = {"short", "long"};
constexpr const char* kSignDisplays[] = {"auto", "never", "always", "exceptZero", "negative"};
constexpr const char* kRoundingModes[] = {
    "ceil", "floor", "expand", "trunc", "halfCeil", "halfFloor", "halfExpand", "halfTrunc", "halfEven",
};
constexpr const char* kRoundingPriorities[] = {"auto", "morePrecision", "lessPrecision"};
constexpr const char* kTrailingZeroDisplays[] = {"auto", "stripIfInteger"};
constexpr const char* kPluralTypes[] = {"cardinal", "ordinal"};
constexpr const char* kGroupings[] = {"auto", "always", "min2", "never"};
constexpr uint16_t kRoundingIncrements[] = {1, 2, 5, 10, 20, 25, 50, 100, 200, 250, 500, 1000, 2000, 2500, 5000};

// The rounding priority as resolvedOptions reports it, which the rounding type alone does not give for compact
// notation's default.
enum {
    Priority_Auto,
    Priority_MorePrecision,
    Priority_LessPrecision,
};
typedef uint8_t Priority;

// The digit options of an object, and which of their slots are set (ECMA-402 #sec-setnfdigitoptions).
struct DigitSlots {
    PrIntlDigitOptions digits;
    bool hasFractionDigits;
    bool hasSignificantDigits;
    Priority priority;
};

// Returns true if `code` is three ASCII letters (ECMA-402 #sec-iswellformedcurrencycode).
bool isWellFormedCurrency(PrStringView code) {
    if (code.size != 3)
        return false;
    for (char c : code) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
            return false;
    }
    return true;
}

// Reads the digit options (ECMA-402 #sec-setnfdigitoptions).
bool readDigitOptions(PrJsRealm* realm, PrJsValue options, uint32_t fractionDefault, uint32_t maximumDefault,
        PrIntlNotation notation, DigitSlots* out) {
    PrIntlDigitOptions& d = out->digits;
    d = prIntlDigitOptionsDefault();
    int32_t integerDigits = 1;
    if (!intlNumberOption(realm, options, "minimumIntegerDigits", 1, 21, 1, &integerDigits))
        return false;
    const char* names[] = {
        "minimumFractionDigits", "maximumFractionDigits", "minimumSignificantDigits",
        "maximumSignificantDigits",
    };
    PrJsValue values[4] = {prJsUndefined(), prJsUndefined(), prJsUndefined(), prJsUndefined()};
    for (uint32_t i = 0; i < 4 && !prJsValueIsUndefined(options); ++i) {
        if (!prJsValueProperty(realm, options, names[i], &values[i]))
            return false;
    }
    d.minimumIntegerDigits = uint8_t(integerDigits);
    int32_t increment = 1;
    uint32_t mode = PrIntlRoundingMode_HalfExpand;
    uint32_t priority = 0;
    uint32_t trailing = 0;
    if (!intlNumberOption(realm, options, "roundingIncrement", 1, 5000, 1, &increment))
        return false;
    bool allowed = false;
    for (uint16_t each : kRoundingIncrements)
        allowed = allowed || each == increment;
    if (!allowed)
        return intlThrow(realm, PrJsErrorKind_RangeError, "roundingIncrement value is out of range.");
    if (!intlEnumOption(realm, options, "roundingMode", kRoundingModes, PrIntlRoundingMode_HalfExpand, &mode) ||
            !intlEnumOption(realm, options, "roundingPriority", kRoundingPriorities, 0, &priority) ||
            !intlEnumOption(realm, options, "trailingZeroDisplay", kTrailingZeroDisplays, 0, &trailing))
        return false;
    if (increment != 1)
        maximumDefault = fractionDefault;
    d.roundingIncrement = uint16_t(increment);
    d.roundingMode = PrIntlRoundingMode(mode);
    d.trailingZeroDisplay = PrIntlTrailingZeroDisplay(trailing);
    bool hasSd = !prJsValueIsUndefined(values[2]) || !prJsValueIsUndefined(values[3]);
    bool hasFd = !prJsValueIsUndefined(values[0]) || !prJsValueIsUndefined(values[1]);
    bool needSd = true;
    bool needFd = true;
    if (priority == Priority_Auto) {
        needSd = hasSd;
        if (needSd || (!hasFd && notation == PrIntlNotation_Compact))
            needFd = false;
    }
    if (needSd) {
        int32_t minimum = 1;
        int32_t maximum = 21;
        if (hasSd && (!intlDefaultNumberOption(realm, values[2], "minimumSignificantDigits", 1, 21, 1, &minimum) ||
                !intlDefaultNumberOption(realm, values[3], "maximumSignificantDigits", minimum, 21, 21, &maximum)))
            return false;
        d.minimumSignificantDigits = uint8_t(minimum);
        d.maximumSignificantDigits = uint8_t(maximum);
    }
    if (needFd) {
        int32_t minimum = int32_t(fractionDefault);
        int32_t maximum = int32_t(maximumDefault);
        if (hasFd) {
            if (!intlDefaultNumberOption(realm, values[0], "minimumFractionDigits", 0, 100, -1, &minimum) ||
                    !intlDefaultNumberOption(realm, values[1], "maximumFractionDigits", 0, 100, -1, &maximum))
                return false;
            if (minimum < 0)
                minimum = maximum < int32_t(fractionDefault) ? maximum : int32_t(fractionDefault);
            else if (maximum < 0)
                maximum = minimum > int32_t(maximumDefault) ? minimum : int32_t(maximumDefault);
            else if (minimum > maximum)
                return intlThrow(realm, PrJsErrorKind_RangeError, "maximumFractionDigits value is out of range.");
        }
        d.minimumFractionDigits = uint8_t(minimum);
        d.maximumFractionDigits = uint8_t(maximum);
    }
    out->hasFractionDigits = needFd;
    out->hasSignificantDigits = needSd;
    out->priority = Priority(priority);
    if (!needSd && !needFd) {
        d.minimumFractionDigits = 0;
        d.maximumFractionDigits = 0;
        d.minimumSignificantDigits = 1;
        d.maximumSignificantDigits = 2;
        d.roundingType = PrIntlRoundingType_MorePrecision;
        out->hasFractionDigits = true;
        out->hasSignificantDigits = true;
        out->priority = Priority_MorePrecision;
    } else if (priority == Priority_Auto) {
        d.roundingType = needSd ? PrIntlRoundingType_SignificantDigits : PrIntlRoundingType_FractionDigits;
    } else {
        d.roundingType = PrIntlRoundingType_LessPrecision;
        if (priority == Priority_MorePrecision)
            d.roundingType = PrIntlRoundingType_MorePrecision;
    }
    if (increment != 1) {
        if (d.roundingType != PrIntlRoundingType_FractionDigits)
            return intlThrow(realm, PrJsErrorKind_TypeError, "roundingIncrement needs fraction digits alone.");
        if (d.maximumFractionDigits != d.minimumFractionDigits)
            return intlThrow(realm, PrJsErrorKind_RangeError, "roundingIncrement needs equal fraction digits.");
    }
    return true;
}

// Defines the digit options of `slots` on a resolvedOptions object, from minimumIntegerDigits through the significant
// digits.
void defineDigits(PrJsRealm* realm, PrJsObject* result, const DigitSlots& slots) {
    const PrIntlDigitOptions& d = slots.digits;
    intlDefine(realm, result, "minimumIntegerDigits", prJsNumber(d.minimumIntegerDigits));
    if (slots.hasFractionDigits) {
        intlDefine(realm, result, "minimumFractionDigits", prJsNumber(d.minimumFractionDigits));
        intlDefine(realm, result, "maximumFractionDigits", prJsNumber(d.maximumFractionDigits));
    }
    if (slots.hasSignificantDigits) {
        intlDefine(realm, result, "minimumSignificantDigits", prJsNumber(d.minimumSignificantDigits));
        intlDefine(realm, result, "maximumSignificantDigits", prJsNumber(d.maximumSignificantDigits));
    }
}

// Defines the rounding options of `slots` on a resolvedOptions object.
void defineRounding(PrJsRealm* realm, PrJsObject* result, const DigitSlots& slots) {
    intlDefine(realm, result, "roundingIncrement", prJsNumber(slots.digits.roundingIncrement));
    intlDefineString(realm, result, "roundingMode", kRoundingModes[slots.digits.roundingMode]);
    intlDefineString(realm, result, "roundingPriority", kRoundingPriorities[slots.priority]);
    intlDefineString(realm, result, "trailingZeroDisplay", kTrailingZeroDisplays[slots.digits.trailingZeroDisplay]);
}

// Reads `value` as an Intl mathematical value (ECMA-402 #sec-tointlmathematicalvalue): a BigInt or a string exactly,
// and anything else as a number.
bool mathematicalValue(PrJsRealm* realm, PrJsValue value, PrIntlNumber* out) {
    PrJsValue primitive = prJsUndefined();
    if (!prJsValueToPrimitive(realm, value, PrJsPreferredType_Number, &primitive))
        return false;
    if (prJsValueIsBigInt(primitive) || prJsValueIsString(primitive)) {
        PrStringView text = {};
        if (!prJsValueToString(realm, primitive, &text))
            return false;
        *out = prIntlNumberFromString(text);
        return true;
    }
    double number = 0;
    if (!prJsValueToNumber(realm, primitive, &number))
        return false;
    *out = prIntlNumberFromDouble(number);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// NumberFormat (ECMA-402 #numberformat-objects)

// The styles of a NumberFormat, in the order of its style option's values.
enum {
    Style_Decimal,
    Style_Percent,
    Style_Currency,
    Style_Unit,
};
typedef uint8_t Style;

// A NumberFormat: its locale's tag, its format, and its options as resolvedOptions reports them.
struct NumberFormat {
    PrRawString tag;
    PrIntlNumberFormat* PR_NULLABLE format;
    DigitSlots slots;
    Style style;
    char currency[3];
    uint8_t currencyDisplay;
    uint8_t currencySign;
    uint8_t unitDisplay;
    PrRawString unit;
};

void numberFormatReset(NumberFormat* format) {
    prRawStringReset(&format->tag);
    prRawStringReset(&format->unit);
    prIntlNumberFormatDestroy(format->format);
    format->format = nullptr;
}

constexpr PrJsHostClass kNumberFormatClass = {
    .name = "Intl.NumberFormat",
    .releaseFn = [](void* handle) {
        numberFormatReset(static_cast<NumberFormat*>(handle));
        prMemoryFree(handle);
    },
};

NumberFormat* PR_NULLABLE numberFormatOf(PrJsValue value) {
    return static_cast<NumberFormat*>(prJsValueHandle(value, &kNumberFormatClass));
}

// Initializes a NumberFormat from its arguments (ECMA-402 #sec-initializenumberformat).
bool numberFormatInit(PrJsRealm* realm, PrJsValue locales, PrJsValue optionsValue, NumberFormat* out) {
    IntlLocaleList list = {};
    PrJsValue options = prJsUndefined();
    uint32_t matcher = 1;
    PrStringView numbering = {};
    bool hasNumbering = false;
    bool ok = intlCanonicalizeLocaleList(realm, locales, &list) && intlCoerceOptions(realm, optionsValue, &options) &&
        intlEnumOption(realm, options, "localeMatcher", kIntlLocaleMatchers, 1, &matcher) &&
        intlStringOption(realm, options, "numberingSystem", {}, &numbering, &hasNumbering);
    if (ok && hasNumbering && !prLocaleIdIsKeywordValue(numbering))
        ok = intlInvalidOption(realm, "numberingSystem", numbering);
    PrIntlNumberFormatOptions o = prIntlNumberFormatOptionsDefault();
    PrIntlLocale locale = 0;
    if (ok)
        intlResolveNumbering(prJsRealmHeap(realm), list, hasNumbering ? numbering : PrStringView{}, &locale,
            &o.numbering, &out->tag);
    intlLocaleListReset(&list);
    // SetNumberFormatUnitOptions (ECMA-402 #sec-setnumberformatunitoptions).
    uint32_t style = 0;
    PrStringView currency = {};
    bool hasCurrency = false;
    uint32_t currencyDisplay = 1;
    uint32_t currencySign = 0;
    PrStringView unit = {};
    bool hasUnit = false;
    uint32_t unitDisplay = 0;
    ok = ok && intlEnumOption(realm, options, "style", kStyles, 0, &style) &&
        intlStringOption(realm, options, "currency", {}, &currency, &hasCurrency);
    // A missing currency or unit is a TypeError as it is read, before the options after it.
    if (ok && style == Style_Currency && !hasCurrency)
        ok = intlThrow(realm, PrJsErrorKind_TypeError, "Currency code is required with currency style.");
    if (ok && hasCurrency && !isWellFormedCurrency(currency))
        ok = intlInvalidOption(realm, "currency", currency);
    ok = ok && intlEnumOption(realm, options, "currencyDisplay", kCurrencyDisplays, 1, &currencyDisplay) &&
        intlEnumOption(realm, options, "currencySign", kCurrencySigns, 0, &currencySign) &&
        intlStringOption(realm, options, "unit", {}, &unit, &hasUnit);
    if (ok && style == Style_Unit && !hasUnit)
        ok = intlThrow(realm, PrJsErrorKind_TypeError, "Unit is required with unit style.");
    PrIntlMeasureUnit measure = {};
    if (ok && hasUnit && !prIntlMeasureUnitFromIdentifier(unit, &measure))
        ok = intlInvalidOption(realm, "unit", unit);
    ok = ok && intlEnumOption(realm, options, "unitDisplay", kUnitDisplays, 0, &unitDisplay);
    if (ok) {
        out->style = Style(style);
        o.style = style == Style_Percent ? PrIntlNumberStyle_Percent : PrIntlNumberStyle_Decimal;
        for (uint32_t i = 0; i < 3 && hasCurrency; ++i) {
            char c = currency.data[i];
            out->currency[i] = c >= 'a' && c <= 'z' ? char(c - 'a' + 'A') : c;
        }
        out->currencyDisplay = uint8_t(currencyDisplay);
        out->currencySign = uint8_t(currencySign);
        out->unitDisplay = uint8_t(unitDisplay);
        if (style == Style_Unit)
            out->unit = prRawStringCopy(unit);
    }
    uint32_t notation = 0;
    ok = ok && intlEnumOption(realm, options, "notation", kNotations, 0, &notation);
    if (ok) {
        o.notation = PrIntlNotation(notation);
        uint32_t minimum = 0;
        uint32_t maximum = style == Style_Percent ? 0 : 3;
        // A currency in standard notation takes its minor unit's digits (ECMA-402 #sec-currencydigits).
        if (style == Style_Currency && notation == PrIntlNotation_Standard) {
            minimum = prIntlCurrencyDigits(PrStringView{out->currency, 3});
            maximum = minimum;
        }
        ok = readDigitOptions(realm, options, minimum, maximum, o.notation, &out->slots);
        o.digits = out->slots.digits;
    }
    uint32_t compactDisplay = 0;
    ok = ok && intlEnumOption(realm, options, "compactDisplay", kCompactDisplays, 0, &compactDisplay);
    o.compactDisplay = PrIntlCompactDisplay(compactDisplay);
    // useGrouping is a boolean or one of its strings (ECMA-402 #sec-getbooleanorstringnumberformatoption).
    o.grouping = o.notation == PrIntlNotation_Compact ? PrIntlGrouping_Min2 : PrIntlGrouping_Auto;
    if (ok && !prJsValueIsUndefined(options)) {
        PrJsValue value = prJsUndefined();
        ok = prJsValueProperty(realm, options, "useGrouping", &value);
        if (ok && prJsValueIsBool(value) && prJsValueBool(value)) {
            o.grouping = PrIntlGrouping_Always;
        } else if (ok && !prJsValueIsUndefined(value)) {
            if (!prJsValueToBoolean(value)) {
                o.grouping = PrIntlGrouping_Never;
            } else {
                PrStringView text = {};
                ok = prJsValueToString(realm, value, &text);
                if (ok && text == "min2")
                    o.grouping = PrIntlGrouping_Min2;
                else if (ok && text == "auto")
                    o.grouping = PrIntlGrouping_Auto;
                else if (ok && text == "always")
                    o.grouping = PrIntlGrouping_Always;
                else if (ok && !(text == "true" || text == "false"))
                    ok = intlInvalidOption(realm, "useGrouping", text);
            }
        }
    }
    uint32_t signDisplay = 0;
    ok = ok && intlEnumOption(realm, options, "signDisplay", kSignDisplays, 0, &signDisplay);
    o.signDisplay = PrIntlSignDisplay(signDisplay);
    if (ok && style == Style_Currency) {
        PrIntlCurrency money = {};
        for (uint32_t i = 0; i < 3; ++i)
            money.code[i] = out->currency[i];
        money.display = PrIntlCurrencyDisplay(currencyDisplay);
        money.sign = PrIntlCurrencySign(currencySign);
        out->format = prIntlNumberFormatCreateCurrency(locale, &o, &money);
    } else if (ok && style == Style_Unit) {
        measure.display = PrIntlUnitDisplay(unitDisplay);
        out->format = prIntlNumberFormatCreateUnit(locale, &o, &measure);
    } else if (ok) {
        out->format = prIntlNumberFormatCreate(locale, &o);
    }
    return ok;
}

// Intl.NumberFormat (ECMA-402 #sec-intl.numberformat), which a call without new chains to its this (ECMA-402
// #sec-chainnumberformat).
bool numberFormatConstruct(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsObject* prototype = nullptr;
    if (!intlPrototypeFrom(call, IntlClass_NumberFormat, &prototype))
        return false;
    NumberFormat* format = allocZeroed<NumberFormat>();
    if (!numberFormatInit(realm, prJsCallArg(call, 0), prJsCallArg(call, 1), format)) {
        kNumberFormatClass.releaseFn(format);
        return false;
    }
    PrJsValue object = prJsObjectValue(intlWrap(realm, IntlClass_NumberFormat, &kNumberFormatClass, format, prototype));
    if (prJsCallIsConstruct(call))
        return prJsCallReturn(call, object);
    return intlChain(call, IntlClass_NumberFormat, object);
}

// Formats `value` as the NumberFormat formats it: a number as a double, and a BigInt or a string by its digits.
bool numberFormatValue(PrJsRealm* realm, const NumberFormat& format, PrJsValue value, PrIntlFormatted* out) {
    if (prJsValueIsNumber(value)) {
        prIntlNumberFormatAppendDouble(format.format, prJsValueNumber(value), out);
        return true;
    }
    PrIntlNumber number = {};
    if (!mathematicalValue(realm, value, &number))
        return false;
    prIntlNumberFormatAppend(format.format, &number, out);
    prIntlNumberReset(&number);
    return true;
}

// Formats `value` with `format`, and sets the call's result to the text, or the parts.
bool formatNumber(PrJsCall* call, const NumberFormat& format, PrJsValue value, bool toParts) {
    PrIntlFormatted formatted = {};
    bool ok = numberFormatValue(prJsCallRealm(call), format, value, &formatted) &&
        intlReturnFormatted(call, formatted, toParts, false);
    prIntlFormattedReset(&formatted);
    return ok;
}

// The function that format returns, bound to its NumberFormat (ECMA-402 #sec-number-format-functions).
bool numberFormatBound(void* PR_NULLABLE, PrJsCall* call) {
    return formatNumber(call, *numberFormatOf(prJsCallHeld(call)), prJsCallArg(call, 0), false);
}

// The NumberFormat of the call's `this`, unwrapped (ECMA-402 #sec-unwrapnumberformat), and its object, or null after
// throwing.
NumberFormat* PR_NULLABLE unwrapThis(PrJsCall* call, PrStringView method, PrJsValue* object) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!intlUnwrap(realm, IntlClass_NumberFormat, &kNumberFormatClass, prJsCallThis(call), object))
        return nullptr;
    NumberFormat* format = numberFormatOf(*object);
    if (format == nullptr)
        intlThrow(realm, PrJsErrorKind_TypeError, method, " called on an object that is not an Intl.NumberFormat");
    return format;
}

bool numberFormatFormat(void* PR_NULLABLE, PrJsCall* call) {
    PrJsValue object = prJsUndefined();
    return unwrapThis(call, "get Intl.NumberFormat.prototype.format", &object) != nullptr &&
        prJsCallReturn(call, intlBoundFunction(call, object, 1, numberFormatBound));
}

bool numberFormatToParts(void* PR_NULLABLE, PrJsCall* call) {
    NumberFormat* format = static_cast<NumberFormat*>(intlThis(call, &kNumberFormatClass,
        "Intl.NumberFormat.prototype.formatToParts"));
    return format != nullptr && formatNumber(call, *format, prJsCallArg(call, 0), true);
}

// Intl.NumberFormat.prototype.formatRange and formatRangeToParts: the range from the first argument to the second
// (ECMA-402 #sec-formatnumericrange), as text or as parts with their sources.
template <bool ToParts>
bool numberFormatRange(void* PR_NULLABLE, PrJsCall* call) {
    NumberFormat* format = static_cast<NumberFormat*>(intlThis(call, &kNumberFormatClass,
        ToParts ? "Intl.NumberFormat.prototype.formatRangeToParts" : "Intl.NumberFormat.prototype.formatRange"));
    if (format == nullptr)
        return false;
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsValue start = prJsCallArg(call, 0);
    PrJsValue end = prJsCallArg(call, 1);
    if (prJsValueIsUndefined(start) || prJsValueIsUndefined(end))
        return intlThrow(realm, PrJsErrorKind_TypeError, "start and end are required.");
    PrIntlNumber x = {};
    PrIntlNumber y = {};
    bool ok = mathematicalValue(realm, start, &x) && mathematicalValue(realm, end, &y);
    if (ok && (x.kind == PrIntlNumberKind_Nan || y.kind == PrIntlNumberKind_Nan))
        ok = intlThrow(realm, PrJsErrorKind_RangeError, "start and end must not be NaN.");
    if (ok) {
        PrIntlFormatted formatted = {};
        prIntlNumberFormatAppendRange(format->format, &x, &y, &formatted);
        intlReturnFormatted(call, formatted, ToParts, true);
        prIntlFormattedReset(&formatted);
    }
    prIntlNumberReset(&x);
    prIntlNumberReset(&y);
    return ok;
}

bool numberFormatResolvedOptions(void* PR_NULLABLE, PrJsCall* call) {
    PrJsValue object = prJsUndefined();
    NumberFormat* format = unwrapThis(call, "Intl.NumberFormat.prototype.resolvedOptions", &object);
    if (format == nullptr)
        return false;
    PrJsRealm* realm = prJsCallRealm(call);
    const PrIntlNumberFormatOptions& o = *prIntlNumberFormatOptions(format->format);
    PrJsObject* result = intlObject(realm);
    intlDefineString(realm, result, "locale", prRawStringView(&format->tag));
    intlDefineString(realm, result, "numberingSystem", prNumberingSystemType(o.numbering));
    intlDefineString(realm, result, "style", kStyles[format->style]);
    if (format->style == Style_Currency) {
        intlDefineString(realm, result, "currency", PrStringView{format->currency, 3});
        intlDefineString(realm, result, "currencyDisplay", kCurrencyDisplays[format->currencyDisplay]);
        intlDefineString(realm, result, "currencySign", kCurrencySigns[format->currencySign]);
    }
    if (format->style == Style_Unit) {
        intlDefineString(realm, result, "unit", prRawStringView(&format->unit));
        intlDefineString(realm, result, "unitDisplay", kUnitDisplays[format->unitDisplay]);
    }
    defineDigits(realm, result, format->slots);
    if (o.grouping == PrIntlGrouping_Never)
        intlDefine(realm, result, "useGrouping", prJsBool(false));
    else
        intlDefineString(realm, result, "useGrouping", kGroupings[o.grouping]);
    intlDefineString(realm, result, "notation", kNotations[o.notation]);
    if (o.notation == PrIntlNotation_Compact)
        intlDefineString(realm, result, "compactDisplay", kCompactDisplays[o.compactDisplay]);
    intlDefineString(realm, result, "signDisplay", kSignDisplays[o.signDisplay]);
    defineRounding(realm, result, format->slots);
    return prJsCallReturn(call, prJsObjectValue(result));
}

constexpr PrJsMember kNumberFormatMembers[] = {
    intlGetter("format", numberFormatFormat),
    intlMethod("formatToParts", 1, numberFormatToParts),
    intlMethod("formatRange", 2, numberFormatRange<false>),
    intlMethod("formatRangeToParts", 2, numberFormatRange<true>),
    intlMethod("resolvedOptions", 0, numberFormatResolvedOptions),
};

// ---------------------------------------------------------------------------------------------------------------------
// PluralRules (ECMA-402 #pluralrules-objects)

// A PluralRules: its locale, its type, and the options that round the numbers that it selects for.
struct PluralRules {
    PrIntlLocale locale;
    PrIntlPluralType type;
    PrIntlNumberFormatOptions options;
    DigitSlots slots;
    PrIntlPluralRules* PR_NULLABLE rules;
};

constexpr PrJsHostClass kPluralRulesClass = {
    .name = "Intl.PluralRules",
    .releaseFn = [](void* handle) {
        prIntlPluralRulesDestroy(static_cast<PluralRules*>(handle)->rules);
        prMemoryFree(handle);
    },
};

PluralRules* PR_NULLABLE pluralRulesThis(PrJsCall* call, PrStringView method) {
    return static_cast<PluralRules*>(intlThis(call, &kPluralRulesClass, method));
}

bool pluralRulesConstruct(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return intlThrow(realm, PrJsErrorKind_TypeError, "Intl.PluralRules is called without new");
    PrJsObject* prototype = nullptr;
    if (!intlPrototypeFrom(call, IntlClass_PluralRules, &prototype))
        return false;
    IntlLocaleList list = {};
    PrJsValue options = prJsUndefined();
    uint32_t matcher = 1;
    uint32_t type = 0;
    uint32_t notation = 0;
    uint32_t compactDisplay = 0;
    PluralRules rules = {};
    rules.options = prIntlNumberFormatOptionsDefault();
    bool ok = intlCanonicalizeLocaleList(realm, prJsCallArg(call, 0), &list) &&
        intlCoerceOptions(realm, prJsCallArg(call, 1), &options) &&
        intlEnumOption(realm, options, "localeMatcher", kIntlLocaleMatchers, 1, &matcher) &&
        intlEnumOption(realm, options, "type", kPluralTypes, 0, &type) &&
        intlEnumOption(realm, options, "notation", kNotations, 0, &notation) &&
        intlEnumOption(realm, options, "compactDisplay", kCompactDisplays, 0, &compactDisplay) &&
        readDigitOptions(realm, options, 0, 3, PrIntlNotation(notation), &rules.slots);
    if (ok) {
        PrIntlLocale fallback = intlDefaultLocale(prJsRealmHeap(realm));
        rules.locale = prIntlLocaleLookup(list.views.data, list.views.count, fallback).locale;
        rules.type = PrIntlPluralType(type);
        rules.options.notation = PrIntlNotation(notation);
        rules.options.compactDisplay = PrIntlCompactDisplay(compactDisplay);
        rules.options.digits = rules.slots.digits;
        rules.rules = prIntlPluralRulesCreate(rules.locale, rules.type, &rules.options);
        PluralRules* handle = alloc<PluralRules>();
        *handle = rules;
        prJsCallReturn(call, prJsObjectValue(intlWrap(realm, IntlClass_PluralRules, &kPluralRulesClass, handle,
            prototype)));
    }
    intlLocaleListReset(&list);
    return ok;
}

bool pluralRulesSelect(void* PR_NULLABLE, PrJsCall* call) {
    PluralRules* rules = pluralRulesThis(call, "Intl.PluralRules.prototype.select");
    double number = 0;
    if (rules == nullptr || !prJsValueToNumber(prJsCallRealm(call), prJsCallArg(call, 0), &number))
        return false;
    return intlReturnText(call, prIntlPluralCategoryName(prIntlPluralRulesSelectDouble(rules->rules, number)));
}

// Intl.PluralRules.prototype.selectRange (ECMA-402 #sec-intl.pluralrules.prototype.selectrange)
bool pluralRulesSelectRange(void* PR_NULLABLE, PrJsCall* call) {
    PluralRules* rules = pluralRulesThis(call, "Intl.PluralRules.prototype.selectRange");
    if (rules == nullptr)
        return false;
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsValue start = prJsCallArg(call, 0);
    PrJsValue end = prJsCallArg(call, 1);
    if (prJsValueIsUndefined(start) || prJsValueIsUndefined(end))
        return intlThrow(realm, PrJsErrorKind_TypeError, "start and end are required.");
    double x = 0;
    double y = 0;
    if (!prJsValueToNumber(realm, start, &x) || !prJsValueToNumber(realm, end, &y))
        return false;
    if (x != x || y != y)
        return intlThrow(realm, PrJsErrorKind_RangeError, "start and end must be numbers.");
    PrIntlPluralCategory a = prIntlPluralRulesSelectDouble(rules->rules, x);
    PrIntlPluralCategory b = prIntlPluralRulesSelectDouble(rules->rules, y);
    return intlReturnText(call, prIntlPluralCategoryName(prIntlPluralSelectRange(rules->locale, a, b)));
}

bool pluralRulesResolvedOptions(void* PR_NULLABLE, PrJsCall* call) {
    PluralRules* rules = pluralRulesThis(call, "Intl.PluralRules.prototype.resolvedOptions");
    if (rules == nullptr)
        return false;
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsObject* result = intlObject(realm);
    intlDefineString(realm, result, "locale", prIntlLocaleTag(rules->locale));
    intlDefineString(realm, result, "type", kPluralTypes[rules->type]);
    intlDefineString(realm, result, "notation", kNotations[rules->options.notation]);
    if (rules->options.notation == PrIntlNotation_Compact)
        intlDefineString(realm, result, "compactDisplay", kCompactDisplays[rules->options.compactDisplay]);
    defineDigits(realm, result, rules->slots);
    PrIntlPluralCategory categories[PrIntlPluralCategory_Count] = {};
    uint32_t count = prIntlPluralCategories(rules->locale, rules->type, categories, PrIntlPluralCategory_Count);
    PrStringView names[PrIntlPluralCategory_Count] = {};
    for (uint32_t i = 0; i < count; ++i)
        names[i] = prIntlPluralCategoryName(categories[i]);
    intlDefine(realm, result, "pluralCategories", intlStringArray(realm, Span<const PrStringView>(names, count)));
    defineRounding(realm, result, rules->slots);
    return prJsCallReturn(call, prJsObjectValue(result));
}

constexpr PrJsMember kPluralRulesMembers[] = {
    intlMethod("select", 1, pluralRulesSelect),
    intlMethod("selectRange", 2, pluralRulesSelectRange),
    intlMethod("resolvedOptions", 0, pluralRulesResolvedOptions),
};

// ---------------------------------------------------------------------------------------------------------------------
// The toLocaleString methods of Number and BigInt (ECMA-402 #sup-number.prototype.tolocalestring)

// Number.prototype.toLocaleString and BigInt.prototype.toLocaleString: the value that the prototype's own valueOf,
// which the function holds, reads from the receiver, formatted as a NumberFormat of the arguments formats it. The
// NumberFormat of a heap's last call of toLocaleString whose locales were undefined or a string and whose options were
// undefined, which no call observes being made: the locales, the empty view for undefined, the default locale then, and
// the NumberFormat.
struct ToLocaleStringCache {
    PrRawString locales;
    bool hasLocales;
    PrIntlLocale defaultLocale;
    bool made;
    NumberFormat format;
};

constexpr char kCacheKey = 0;

ToLocaleStringCache* cacheOf(PrJsHeap* heap) {
    ToLocaleStringCache* cache = static_cast<ToLocaleStringCache*>(prJsHeapData(heap, &kCacheKey));
    if (cache == nullptr) {
        cache = allocZeroed<ToLocaleStringCache>();
        prJsHeapSetData(heap, &kCacheKey, cache, [](void* data) {
            ToLocaleStringCache* held = static_cast<ToLocaleStringCache*>(data);
            prRawStringReset(&held->locales);
            numberFormatReset(&held->format);
            prMemoryFree(held);
        }, nullptr);
    }
    return cache;
}

// Returns the cached NumberFormat of `locales`, which is undefined or a string, making it if the cache holds another.
// Returns null, with an exception pending, if the locales are not well-formed.
const NumberFormat* PR_NULLABLE cachedFormat(PrJsRealm* realm, PrJsValue locales) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    ToLocaleStringCache* cache = cacheOf(heap);
    PrStringView key = {};
    bool hasLocales = !prJsValueIsUndefined(locales);
    if (hasLocales)
        key = prJsStringView(locales);
    PrIntlLocale defaultLocale = intlDefaultLocale(heap);
    if (cache->made && cache->hasLocales == hasLocales && prRawStringView(&cache->locales) == key &&
            cache->defaultLocale == defaultLocale)
        return &cache->format;
    NumberFormat made = {};
    if (!numberFormatInit(realm, locales, prJsUndefined(), &made)) {
        numberFormatReset(&made);
        return nullptr;
    }
    numberFormatReset(&cache->format);
    prRawStringReset(&cache->locales);
    *cache = {
        .locales = prRawStringCopy(key),
        .hasLocales = hasLocales,
        .defaultLocale = defaultLocale,
        .made = true,
        .format = made,
    };
    return &cache->format;
}

bool toLocaleString(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsValue value = prJsUndefined();
    if (!prJsCall(realm, prJsCallHeld(call), prJsCallThis(call), nullptr, 0, &value))
        return false;
    PrJsValue locales = prJsCallArg(call, 0);
    PrJsValue options = prJsCallArg(call, 1);
    if (prJsValueIsUndefined(options) && (prJsValueIsUndefined(locales) || prJsValueIsString(locales))) {
        const NumberFormat* format = cachedFormat(realm, locales);
        return format != nullptr && formatNumber(call, *format, value, false);
    }
    NumberFormat format = {};
    bool ok = numberFormatInit(realm, locales, options, &format) && formatNumber(call, format, value, false);
    numberFormatReset(&format);
    return ok;
}

// Replaces the toLocaleString method of the prototype of the global constructor `name`.
void replaceToLocaleString(PrJsRealm* realm, PrStringView name) {
    PrJsObject* prototype = intlBuiltinPrototype(realm, name);
    if (prototype == nullptr)
        return;
    PrJsValue valueOf = prJsObjectOwnProperty(prJsRealmHeap(realm), prototype, "valueOf");
    intlReplaceMethod(realm, name, "toLocaleString", 0, toLocaleString, nullptr, valueOf);
}

} // namespace

void intlBindNumbers(PrJsRealm* realm, IntlRealm* data, PrJsObject* intl) {
    PrJsObject* objectPrototype = prJsRealmObjectPrototype(realm);
    intlDefineClass(realm, data, intl, objectPrototype, {
        .id = IntlClass_NumberFormat,
        .name = "NumberFormat",
        .hostClass = &kNumberFormatClass,
        .members = kNumberFormatMembers,
        .memberCount = countOf(kNumberFormatMembers),
        .construct = numberFormatConstruct,
        .length = 0,
    });
    intlDefineClass(realm, data, intl, objectPrototype, {
        .id = IntlClass_PluralRules,
        .name = "PluralRules",
        .hostClass = &kPluralRulesClass,
        .members = kPluralRulesMembers,
        .memberCount = countOf(kPluralRulesMembers),
        .construct = pluralRulesConstruct,
        .length = 0,
    });
    replaceToLocaleString(realm, "Number");
    replaceToLocaleString(realm, "BigInt");
}

} // namespace pr_impl
