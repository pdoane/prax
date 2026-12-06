// JavaScript binding of ECMA-402's Intl.DurationFormat, over lib/intl's duration formats (pr/intl_duration_format.h).
//
// ECMA-402 - https://tc39.es/ecma402/#durationformat-objects

#include "intl/js/src/intl_js_duration.h"

#include "pr/alloc.h"
#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/intl_duration_format.h"
#include "pr/intl_number.h"
#include "pr/locale_id.h"
#include "pr/memory.h"
#include "pr/raw_string.h"
#include "pr/text_buffer.h"

namespace pr_impl {

namespace {

constexpr const char* kStyles[] = {"long", "short", "narrow", "digital"};
constexpr const char* kDisplays[] = {"auto", "always"};

// The names of the unit styles, as the options and resolvedOptions write them: a fractional unit is "numeric".
constexpr const char* kUnitStyles[] = {"long", "short", "narrow", "numeric", "2-digit", "numeric"};
constexpr const char* kUnits[] = {
    "years", "months", "weeks", "days", "hours", "minutes", "seconds", "milliseconds",
    "microseconds", "nanoseconds",
};
constexpr const char* kDisplayFields[] = {
    "yearsDisplay", "monthsDisplay", "weeksDisplay", "daysDisplay",
    "hoursDisplay", "minutesDisplay", "secondsDisplay", "millisecondsDisplay",
    "microsecondsDisplay", "nanosecondsDisplay",
};

// A DurationFormat: its locale's tag, and its format.
struct DurationFormat {
    PrRawString tag;
    PrIntlDurationFormat* PR_NULLABLE format;
};

constexpr PrJsHostClass kDurationFormatClass = {
    .name = "Intl.DurationFormat",
    .releaseFn = [](void* handle) {
        DurationFormat* format = static_cast<DurationFormat*>(handle);
        prRawStringReset(&format->tag);
        prIntlDurationFormatDestroy(format->format);
        prMemoryFree(format);
    },
};

DurationFormat* PR_NULLABLE durationFormatThis(PrJsCall* call, PrStringView method) {
    return static_cast<DurationFormat*>(intlThis(call, &kDurationFormatClass, method));
}

// Reads a unit's style and display (ECMA-402 #sec-getdurationunitoptions), after the previous unit's style. Returns
// false with an exception pending.
bool unitOptions(PrJsRealm* realm, PrJsValue options, PrIntlDurationUnit unit, PrIntlDurationStyle base,
        PrIntlDurationUnitStyle previous, bool hasPrevious, PrIntlDurationUnitOptions* out) {
    bool clock = unit >= PrIntlDurationUnit_Hours && unit <= PrIntlDurationUnit_Seconds;
    bool subsecond = unit >= PrIntlDurationUnit_Milliseconds;
    // Years through days have names alone, hours through seconds two digits too, and subseconds numbers.
    uint32_t styleCount = unit < PrIntlDurationUnit_Hours ? 3 : clock ? 5 : 4;
    PrStringView text = {};
    bool given = false;
    uint32_t index = 0;
    if (!intlStringOption(realm, options, kUnits[unit], Span<const char* const>{kUnitStyles, styleCount}, &text, &given, &index))
        return false;
    PrIntlDurationUnitStyle style = PrIntlDurationUnitStyle(index);
    bool numericBefore = hasPrevious && (previous == PrIntlDurationUnitStyle_Fractional ||
        previous == PrIntlDurationUnitStyle_Numeric || previous == PrIntlDurationUnitStyle_TwoDigit);
    uint32_t displayDefault = 1;
    if (!given) {
        if (base == PrIntlDurationStyle_Digital) {
            if (!clock)
                displayDefault = 0;
            style = unit < PrIntlDurationUnit_Hours ? PrIntlDurationUnitStyle_Short : PrIntlDurationUnitStyle_Numeric;
        } else if (numericBefore) {
            if (unit != PrIntlDurationUnit_Minutes && unit != PrIntlDurationUnit_Seconds)
                displayDefault = 0;
            style = PrIntlDurationUnitStyle_Numeric;
        } else {
            displayDefault = 0;
            style = PrIntlDurationUnitStyle(base);
        }
    }
    if (style == PrIntlDurationUnitStyle_Numeric && subsecond) {
        style = PrIntlDurationUnitStyle_Fractional;
        displayDefault = 0;
    }
    uint32_t display = 0;
    if (!intlEnumOption(realm, options, kDisplayFields[unit], kDisplays, displayDefault, &display))
        return false;
    bool fractional = style == PrIntlDurationUnitStyle_Fractional;
    bool invalid = (display == 1 && fractional) || (hasPrevious && previous == PrIntlDurationUnitStyle_Fractional &&
        !fractional);
    if (numericBefore && !fractional && style != PrIntlDurationUnitStyle_Numeric &&
            style != PrIntlDurationUnitStyle_TwoDigit)
        invalid = true;
    if (invalid)
        return intlThrow(realm, PrJsErrorKind_RangeError, "Invalid style for ", kUnits[unit]);
    if (numericBefore && (unit == PrIntlDurationUnit_Minutes || unit == PrIntlDurationUnit_Seconds))
        style = PrIntlDurationUnitStyle_TwoDigit;
    *out = PrIntlDurationUnitOptions{.style = style, .display = PrIntlDurationDisplay(display)};
    return true;
}

// Intl.DurationFormat (ECMA-402 #sec-Intl.DurationFormat).
bool durationFormatConstruct(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return intlThrow(realm, PrJsErrorKind_TypeError, "Intl.DurationFormat is called without new");
    PrJsObject* prototype = nullptr;
    if (!intlPrototypeFrom(call, IntlClass_DurationFormat, &prototype))
        return false;
    IntlLocaleList list = {};
    PrJsValue options = prJsUndefined();
    uint32_t matcher = 1;
    PrStringView numbering = {};
    bool hasNumbering = false;
    uint32_t style = 1;
    bool ok = intlCanonicalizeLocaleList(realm, prJsCallArg(call, 0), &list) &&
        intlOptionsObject(realm, prJsCallArg(call, 1), &options) &&
        intlEnumOption(realm, options, "localeMatcher", kIntlLocaleMatchers, 1, &matcher) &&
        intlStringOption(realm, options, "numberingSystem", {}, &numbering, &hasNumbering);
    if (ok && hasNumbering && !prLocaleIdIsKeywordValue(numbering))
        ok = intlInvalidOption(realm, "numberingSystem", numbering);
    PrIntlDurationFormatOptions o = {};
    PrIntlLocale locale = 0;
    PrRawString tag = {};
    if (ok)
        intlResolveNumbering(prJsRealmHeap(realm), list, hasNumbering ? numbering : PrStringView{}, &locale,
            &o.numbering, &tag);
    intlLocaleListReset(&list);
    ok = ok && intlEnumOption(realm, options, "style", kStyles, 1, &style);
    o.style = PrIntlDurationStyle(style);
    // Each unit's options follow the previous clock or subsecond unit's style.
    PrIntlDurationUnitStyle previous = PrIntlDurationUnitStyle_Long;
    bool hasPrevious = false;
    for (uint32_t u = 0; ok && u < PrIntlDurationUnit_Count; ++u) {
        ok = unitOptions(realm, options, PrIntlDurationUnit(u), o.style, previous, hasPrevious, &o.units[u]);
        if (u >= PrIntlDurationUnit_Hours) {
            previous = o.units[u].style;
            hasPrevious = true;
        }
    }
    int32_t fraction = -1;
    ok = ok && intlNumberOption(realm, options, "fractionalDigits", 0, 9, -1, &fraction);
    o.fractionalDigits = int8_t(fraction);
    if (ok) {
        DurationFormat* format = alloc<DurationFormat>();
        *format = {.tag = tag, .format = prIntlDurationFormatCreate(locale, &o)};
        tag = {};
        prJsCallReturn(call, prJsObjectValue(intlWrap(realm, IntlClass_DurationFormat, &kDurationFormatClass, format,
            prototype)));
    }
    prRawStringReset(&tag);
    return ok;
}

// Reads a duration record (ECMA-402 #sec-todurationrecord): each unit's integer, in the order of their names, of which
// one at least is given, all of one sign and in range (ECMA-402 #sec-isvalidduration). Returns false with an exception
// pending.
bool durationOf(PrJsRealm* realm, PrJsValue input, PrIntlDuration* out) {
    if (prJsValueObject(input) == nullptr) {
        if (prJsValueIsString(input))
            return intlThrow(realm, PrJsErrorKind_RangeError, "Invalid duration");
        return intlThrow(realm, PrJsErrorKind_TypeError, "A duration must be an object");
    }
    *out = {};
    // The units in the order of their names: days, hours, microseconds, milliseconds, minutes, months, nanoseconds,
    // seconds, weeks, years.
    static const PrIntlDurationUnit kOrder[] = {
        PrIntlDurationUnit_Days, PrIntlDurationUnit_Hours, PrIntlDurationUnit_Microseconds,
        PrIntlDurationUnit_Milliseconds, PrIntlDurationUnit_Minutes, PrIntlDurationUnit_Months,
        PrIntlDurationUnit_Nanoseconds, PrIntlDurationUnit_Seconds, PrIntlDurationUnit_Weeks,
        PrIntlDurationUnit_Years,
    };
    bool any = false;
    for (PrIntlDurationUnit unit : kOrder) {
        PrJsValue value = prJsUndefined();
        if (!prJsValueProperty(realm, input, kUnits[unit], &value))
            return false;
        if (prJsValueIsUndefined(value))
            continue;
        any = true;
        double number = 0;
        if (!prJsValueToNumber(realm, value, &number))
            return false;
        // ToIntegerIfIntegral: an integer, and no other number.
        if (!prF64IsFinite(number) || prF64Trunc(number) != number)
            return intlThrow(realm, PrJsErrorKind_RangeError, kUnits[unit], " must be an integer");
        out->values[unit] = number + 0.0;
    }
    if (!any)
        return intlThrow(realm, PrJsErrorKind_TypeError, "A duration needs a unit");
    if (!prIntlDurationIsValid(out))
        return intlThrow(realm, PrJsErrorKind_RangeError, "Invalid duration");
    return true;
}

// format and formatToParts (ECMA-402 #sec-Intl.DurationFormat.prototype.format).
template <bool ToParts>
bool durationFormatFormat(void* PR_NULLABLE, PrJsCall* call) {
    DurationFormat* format = durationFormatThis(call,
        ToParts ? "Intl.DurationFormat.prototype.formatToParts" : "Intl.DurationFormat.prototype.format");
    PrIntlDuration duration = {};
    if (format == nullptr || !durationOf(prJsCallRealm(call), prJsCallArg(call, 0), &duration))
        return false;
    PrIntlFormatted formatted = {};
    prIntlDurationFormatAppend(format->format, &duration, &formatted);
    bool ok = intlReturnFormatted(call, formatted, ToParts, false);
    prIntlFormattedReset(&formatted);
    return ok;
}

bool durationFormatResolvedOptions(void* PR_NULLABLE, PrJsCall* call) {
    DurationFormat* format = durationFormatThis(call, "Intl.DurationFormat.prototype.resolvedOptions");
    if (format == nullptr)
        return false;
    PrJsRealm* realm = prJsCallRealm(call);
    const PrIntlDurationFormatOptions& o = *prIntlDurationFormatOptions(format->format);
    PrJsObject* result = intlObject(realm);
    intlDefineString(realm, result, "locale", prRawStringView(&format->tag));
    intlDefineString(realm, result, "numberingSystem", prNumberingSystemType(o.numbering));
    intlDefineString(realm, result, "style", kStyles[o.style]);
    for (uint32_t u = 0; u < PrIntlDurationUnit_Count; ++u) {
        intlDefineString(realm, result, kUnits[u], kUnitStyles[o.units[u].style]);
        intlDefineString(realm, result, kDisplayFields[u], kDisplays[o.units[u].display]);
    }
    if (o.fractionalDigits >= 0)
        intlDefine(realm, result, "fractionalDigits", prJsNumber(o.fractionalDigits));
    return prJsCallReturn(call, prJsObjectValue(result));
}

constexpr PrJsMember kDurationFormatMembers[] = {
    intlMethod("format", 1, durationFormatFormat<false>),
    intlMethod("formatToParts", 1, durationFormatFormat<true>),
    intlMethod("resolvedOptions", 0, durationFormatResolvedOptions),
};

} // namespace

void intlBindDurations(PrJsRealm* realm, IntlRealm* data, PrJsObject* intl) {
    intlDefineClass(realm, data, intl, prJsRealmObjectPrototype(realm), {
        .id = IntlClass_DurationFormat,
        .name = "DurationFormat",
        .hostClass = &kDurationFormatClass,
        .members = kDurationFormatMembers,
        .memberCount = countOf(kDurationFormatMembers),
        .construct = durationFormatConstruct,
        .length = 0,
    });
}

} // namespace pr_impl
