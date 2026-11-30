// JavaScript binding of ECMA-402's Intl.DateTimeFormat, over lib/intl's date formats (pr/intl_date_format.h), and the
// toLocaleString methods of Date that format with it. The default time zone is the heap's local time zone
// (prJsHeapLocalTimeZone), which Date's local time is too.
//
// ECMA-402 - https://tc39.es/ecma402/#datetimeformat-objects

#include "intl/js/src/intl_js_date.h"

#include "pr/alloc.h"
#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/intl.h"
#include "pr/intl_calendar.h"
#include "pr/intl_date_format.h"
#include "pr/intl_number.h"
#include "pr/intl_region.h"
#include "pr/locale.h"
#include "pr/locale_id.h"
#include "pr/locale_preferences.h"
#include "pr/memory.h"
#include "pr/raw_string.h"
#include "pr/text_buffer.h"
#include "pr/time_zone.h"

namespace pr_impl {

namespace {

constexpr const char* kHourCycles[] = {"h11", "h12", "h23", "h24"};
constexpr const char* kTexts[] = {"narrow", "short", "long"};
constexpr const char* kNumerics[] = {"numeric", "2-digit"};
constexpr const char* kMonths[] = {"numeric", "2-digit", "narrow", "short", "long"};
constexpr const char* kZoneNames[] = {"short", "long", "shortOffset", "longOffset", "shortGeneric", "longGeneric"};
constexpr const char* kFormatMatchers[] = {"basic", "best fit"};
constexpr const char* kStyles[] = {"full", "long", "medium", "short"};

// The largest magnitude of a time value (ECMA-262 #sec-timeclip).
constexpr double kMaxTime = 8.64e15;

// A DateTimeFormat: its locale's tag, its format, and its time zone's identifier as resolvedOptions reports it.
struct DateTimeFormatObject {
    PrRawString tag;
    PrRawString timeZone;
    PrIntlDateTimeFormat* PR_NULLABLE format;
};

void dateTimeFormatReset(DateTimeFormatObject* format) {
    prRawStringReset(&format->tag);
    prRawStringReset(&format->timeZone);
    prIntlDateTimeFormatDestroy(format->format);
    format->format = nullptr;
}

constexpr PrJsHostClass kDateTimeFormatClass = {
    .name = "Intl.DateTimeFormat",
    .releaseFn = [](void* handle) {
        dateTimeFormatReset(static_cast<DateTimeFormatObject*>(handle));
        prMemoryFree(handle);
    },
};

DateTimeFormatObject* PR_NULLABLE dateTimeFormatOf(PrJsValue value) {
    return static_cast<DateTimeFormatObject*>(prJsValueHandle(value, &kDateTimeFormatClass));
}

// Returns the hour cycles of a locale's clocks, as its region and language say.
PrIntlHourCycles localeHourCycles(PrStringView tag) {
    PrLocalePreferences preferences = prLocalePreferencesFromId(tag);
    PrRegion region = prLocalePreferencesRegion(tag, &preferences);
    return prIntlRegionHourCycles(region, prLocaleLanguage(prLocaleFromId(tag)));
}

// What a format must have, and what it has by default, as the callers of CreateDateTimeFormat ask (ECMA-402
// #sec-createdatetimeformat).
enum {
    Fields_Date,
    Fields_Time,
    Fields_Any,
    Fields_All,
};
typedef uint8_t Fields;

// Initializes a DateTimeFormat from its arguments (ECMA-402 #sec-createdatetimeformat).
bool dateTimeFormatInit(PrJsRealm* realm, PrJsValue locales, PrJsValue optionsValue, Fields required, Fields defaults,
        DateTimeFormatObject* out) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    IntlLocaleList list = {};
    PrJsValue options = prJsUndefined();
    uint32_t matcher = 1;
    PrStringView calendarOption = {};
    bool hasCalendar = false;
    PrStringView numberingOption = {};
    bool hasNumbering = false;
    bool hour12 = false;
    bool hasHour12 = false;
    PrStringView cycleOption = {};
    bool hasCycle = false;
    uint32_t cycleIndex = 0;
    bool ok = intlCanonicalizeLocaleList(realm, locales, &list) && intlCoerceOptions(realm, optionsValue, &options) &&
        intlEnumOption(realm, options, "localeMatcher", kIntlLocaleMatchers, 1, &matcher) &&
        intlStringOption(realm, options, "calendar", {}, &calendarOption, &hasCalendar);
    if (ok && hasCalendar && !prLocaleIdIsKeywordValue(calendarOption))
        ok = intlInvalidOption(realm, "calendar", calendarOption);
    ok = ok && intlStringOption(realm, options, "numberingSystem", {}, &numberingOption, &hasNumbering);
    if (ok && hasNumbering && !prLocaleIdIsKeywordValue(numberingOption))
        ok = intlInvalidOption(realm, "numberingSystem", numberingOption);
    ok = ok && intlBooleanOption(realm, options, "hour12", &hour12, &hasHour12) &&
        intlStringOption(realm, options, "hourCycle", kHourCycles, &cycleOption, &hasCycle, &cycleIndex);
    // hour12 overrides hourCycle, and the locale's -u-hc with it.
    if (hasHour12)
        hasCycle = false;

    // ResolveLocale with the keys ca, hc and nu (ECMA-402 #sec-resolvelocale).
    PrIntlLocaleMatch match = {};
    PrStringView requested = {};
    if (ok) {
        match = prIntlLocaleLookup(list.views.data, list.views.count, intlDefaultLocale(heap));
        if (match.requested != kPrIntlRequestedNone)
            requested = list.views.data[match.requested];
    }
    PrIntlDateTimeFormatOptions o = {};
    PrStringView value = {};
    // Each key takes the keyword's value where it is one that lib/intl formats, and the option's where it gives another
    // such value. The tag keeps a keyword whose value is the one taken.
    auto knownCalendar = [](PrCalendar c) {
        return c != PrCalendar_None &&
            (prIntlCalendarIsAvailable(c) || prIntlCalendarAvailable(c) != PrCalendar_Gregory);
    };
    PrCalendar calendar = PrCalendar_None;
    bool calendarKeyword = false;
    if (ok && prLocaleIdKeyword(requested, "ca", &value) && knownCalendar(prCalendarFromType(value))) {
        calendar = prCalendarFromType(value);
        calendarKeyword = true;
    }
    if (ok && hasCalendar && knownCalendar(prCalendarFromType(calendarOption)) &&
            prCalendarFromType(calendarOption) != calendar) {
        calendar = prCalendarFromType(calendarOption);
        calendarKeyword = false;
    }
    // hour12 sets the hour cycle aside, the keyword's with it.
    PrHourCycle cycle = PrHourCycle_None;
    bool cycleKeyword = false;
    if (ok && !hasHour12 && prLocaleIdKeyword(requested, "hc", &value)) {
        for (uint32_t i = 0; i < countOf(kHourCycles); ++i) {
            if (value == kHourCycles[i]) {
                cycle = PrHourCycle(PrHourCycle_H11 + i);
                cycleKeyword = true;
            }
        }
    }
    if (hasCycle && PrHourCycle(PrHourCycle_H11 + cycleIndex) != cycle) {
        cycle = PrHourCycle(PrHourCycle_H11 + cycleIndex);
        cycleKeyword = false;
    }
    PrNumberingSystem numbering = PrNumberingSystem_None;
    bool numberingKeyword = false;
    if (ok && prLocaleIdKeyword(requested, "nu", &value) &&
            prIntlNumberingSystemIsNumeric(prNumberingSystemFromType(value))) {
        numbering = prNumberingSystemFromType(value);
        numberingKeyword = true;
    }
    if (ok && hasNumbering && prIntlNumberingSystemIsNumeric(prNumberingSystemFromType(numberingOption)) &&
            prNumberingSystemFromType(numberingOption) != numbering) {
        numbering = prNumberingSystemFromType(numberingOption);
        numberingKeyword = false;
    }
    if (ok) {
        PrLocaleIdChange keywords[3];
        uint32_t keywordCount = 0;
        if (calendarKeyword)
            keywords[keywordCount++] = {"ca", prCalendarType(calendar)};
        if (cycleKeyword)
            keywords[keywordCount++] = {"hc", kHourCycles[cycle - PrHourCycle_H11]};
        if (numberingKeyword)
            keywords[keywordCount++] = {"nu", prNumberingSystemType(numbering)};
        PrTextBuffer tag = {};
        PrLocaleIdChanges changes = {};
        changes.keywords = keywords;
        changes.keywordCount = keywordCount;
        prLocaleIdChange(prIntlLocaleTag(match.locale), &changes, &tag);
        out->tag = prTextBufferTake(&tag);
    }
    intlLocaleListReset(&list);
    o.calendar = calendar;
    o.numbering = numbering;

    // The time zone: the heap's local zone, a zone of the database by any of its names, or an offset.
    PrJsValue zoneValue = prJsUndefined();
    ok = ok && (prJsValueIsUndefined(options) || prJsValueProperty(realm, options, "timeZone", &zoneValue));
    if (ok && prJsValueIsUndefined(zoneValue)) {
        o.timeZone = prJsHeapLocalTimeZone(heap);
        out->timeZone = prRawStringCopy(prTimeZoneName(o.timeZone));
    } else if (ok) {
        PrStringView name = {};
        ok = prJsValueToString(realm, zoneValue, &name);
        PrStringView spelled = {};
        if (ok && (o.timeZone = prTimeZoneFromName(name, &spelled)) != kPrTimeZoneMissing) {
            out->timeZone = prRawStringCopy(spelled);
        } else if (ok) {
            ok = intlThrow(realm, PrJsErrorKind_RangeError, "Invalid time zone specified: ", name);
        }
    }

    // The fields, in the order of ECMA-402's Table 7.
    uint32_t weekday = 0;
    uint32_t era = 0;
    uint32_t year = 0;
    uint32_t month = 0;
    uint32_t day = 0;
    uint32_t dayPeriod = 0;
    uint32_t hour = 0;
    uint32_t minute = 0;
    uint32_t second = 0;
    int32_t fraction = 0;
    uint32_t zoneName = 0;
    // An enum option's index plus one, or zero where it is not given.
    auto field = [&](PrStringView name, Span<const char* const> values, uint32_t* result) {
        PrStringView text = {};
        bool given = false;
        uint32_t index = 0;
        if (!intlStringOption(realm, options, name, values, &text, &given, &index))
            return false;
        *result = given ? index + 1 : 0;
        return true;
    };
    ok = ok && field("weekday", kTexts, &weekday) && field("era", kTexts, &era) && field("year", kNumerics, &year) &&
        field("month", kMonths, &month) && field("day", kNumerics, &day) && field("dayPeriod", kTexts, &dayPeriod) &&
        field("hour", kNumerics, &hour) && field("minute", kNumerics, &minute) && field("second", kNumerics, &second) &&
        intlNumberOption(realm, options, "fractionalSecondDigits", 1, 3, 0, &fraction) &&
        field("timeZoneName", kZoneNames, &zoneName);
    bool explicitFields = weekday || era || year || month || day || dayPeriod || hour || minute || second || fraction || zoneName;
    uint32_t formatMatcher = 1;
    uint32_t dateStyle = 0;
    uint32_t timeStyle = 0;
    ok = ok && intlEnumOption(realm, options, "formatMatcher", kFormatMatchers, 1, &formatMatcher) &&
        field("dateStyle", kStyles, &dateStyle) && field("timeStyle", kStyles, &timeStyle);
    if (ok && (dateStyle || timeStyle)) {
        if (explicitFields)
            ok = intlThrow(realm, PrJsErrorKind_TypeError, "Can't set a date or time field with dateStyle or timeStyle");
        else if (required == Fields_Date && timeStyle)
            ok = intlThrow(realm, PrJsErrorKind_TypeError, "Invalid option : timeStyle");
        else if (required == Fields_Time && dateStyle)
            ok = intlThrow(realm, PrJsErrorKind_TypeError, "Invalid option : dateStyle");
    } else if (ok) {
        bool needDefaults = true;
        if (required == Fields_Date || required == Fields_Any)
            needDefaults = needDefaults && !weekday && !year && !month && !day;
        if (required == Fields_Time || required == Fields_Any)
            needDefaults = needDefaults && !dayPeriod && !hour && !minute && !second && !fraction;
        if (needDefaults && (defaults == Fields_Date || defaults == Fields_All))
            year = month = day = 1;
        if (needDefaults && (defaults == Fields_Time || defaults == Fields_All))
            hour = minute = second = 1;
    }
    if (ok) {
        // A field's option index plus one maps to the C API's values.
        static const PrIntlDateText kText[] = {
            PrIntlDateText_None, PrIntlDateText_Narrow, PrIntlDateText_Short, PrIntlDateText_Long,
        };
        static const PrIntlDateNumeric kNumeric[] = {
            PrIntlDateNumeric_None, PrIntlDateNumeric_Numeric, PrIntlDateNumeric_TwoDigit,
        };
        static const PrIntlDateMonth kMonth[] = {
            PrIntlDateMonth_None, PrIntlDateMonth_Numeric, PrIntlDateMonth_TwoDigit,
            PrIntlDateMonth_Narrow, PrIntlDateMonth_Short, PrIntlDateMonth_Long,
        };
        o.weekday = kText[weekday];
        o.era = kText[era];
        o.year = kNumeric[year];
        o.month = kMonth[month];
        o.day = kNumeric[day];
        o.dayPeriod = kText[dayPeriod];
        o.hour = kNumeric[hour];
        o.minute = kNumeric[minute];
        o.second = kNumeric[second];
        o.fractionalSecondDigits = uint8_t(fraction);
        o.timeZoneName = PrIntlDateZoneName(zoneName);
        o.dateStyle = PrIntlDateStyle(dateStyle);
        o.timeStyle = PrIntlDateStyle(timeStyle);
        // hour12 chooses the locale's 12-hour or 24-hour cycle (ECMA-402 #sec-createdatetimeformat).
        if (hasHour12) {
            PrIntlHourCycles cycles = localeHourCycles(prRawStringView(&out->tag));
            cycle = hour12 ? cycles.twelveHour : cycles.twentyFourHour;
        }
        o.hourCycle = cycle;
        out->format = prIntlDateTimeFormatCreate(match.locale, &o);
    }
    return ok;
}

// Intl.DateTimeFormat (ECMA-402 #sec-intl.datetimeformat), which a call without new chains to its this (ECMA-402
// #sec-chaindatetimeformat).
bool dateTimeFormatConstruct(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsObject* prototype = nullptr;
    if (!intlPrototypeFrom(call, IntlClass_DateTimeFormat, &prototype))
        return false;
    DateTimeFormatObject* format = allocZeroed<DateTimeFormatObject>();
    if (!dateTimeFormatInit(realm, prJsCallArg(call, 0), prJsCallArg(call, 1), Fields_Any, Fields_Date, format)) {
        kDateTimeFormatClass.releaseFn(format);
        return false;
    }
    PrJsValue object =
        prJsObjectValue(intlWrap(realm, IntlClass_DateTimeFormat, &kDateTimeFormatClass, format, prototype));
    if (prJsCallIsConstruct(call))
        return prJsCallReturn(call, object);
    return intlChain(call, IntlClass_DateTimeFormat, object);
}

// Sets `*out` to `time` as TimeClip gives it (ECMA-262 #sec-timeclip), or throws the RangeError for a time beyond its
// range.
bool clipTime(PrJsRealm* realm, double time, double* out) {
    if (!prF64IsFinite(time) || prF64Abs(time) > kMaxTime)
        return intlThrow(realm, PrJsErrorKind_RangeError, "Invalid time value");
    *out = prF64Trunc(time) + 0.0;
    return true;
}

// Reads a moment: now for undefined, or else the value as a number, clipped to a time value (ECMA-402
// #sec-datetime-format-functions). Returns false with a RangeError pending for a moment that is not a time value.
bool momentOf(PrJsRealm* realm, PrJsValue value, double* out) {
    double time = 0;
    if (prJsValueIsUndefined(value))
        time = prJsRealmNow(realm);
    else if (!prJsValueToNumber(realm, value, &time))
        return false;
    return clipTime(realm, time, out);
}

// Formats the moment `value` with `format`, and sets the call's result to the text, or the parts.
bool formatMoment(PrJsCall* call, const DateTimeFormatObject& format, PrJsValue value, bool toParts) {
    double time = 0;
    if (!momentOf(prJsCallRealm(call), value, &time))
        return false;
    PrIntlFormatted formatted = {};
    prIntlDateTimeFormatAppend(format.format, time, &formatted);
    bool ok = intlReturnFormatted(call, formatted, toParts, false);
    prIntlFormattedReset(&formatted);
    return ok;
}

// The function that format returns, bound to its DateTimeFormat (ECMA-402 #sec-datetime-format-functions).
bool dateTimeFormatBound(void* PR_NULLABLE, PrJsCall* call) {
    return formatMoment(call, *dateTimeFormatOf(prJsCallHeld(call)), prJsCallArg(call, 0), false);
}

// The DateTimeFormat of the call's `this`, unwrapped (ECMA-402 #sec-unwrapdatetimeformat), and its object, or null
// after throwing.
DateTimeFormatObject* PR_NULLABLE unwrapThis(PrJsCall* call, PrStringView method, PrJsValue* object) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!intlUnwrap(realm, IntlClass_DateTimeFormat, &kDateTimeFormatClass, prJsCallThis(call), object))
        return nullptr;
    DateTimeFormatObject* format = dateTimeFormatOf(*object);
    if (format == nullptr)
        intlThrow(realm, PrJsErrorKind_TypeError, method, " called on an object that is not an Intl.DateTimeFormat");
    return format;
}

bool dateTimeFormatFormat(void* PR_NULLABLE, PrJsCall* call) {
    PrJsValue object = prJsUndefined();
    return unwrapThis(call, "get Intl.DateTimeFormat.prototype.format", &object) != nullptr &&
        prJsCallReturn(call, intlBoundFunction(call, object, 1, dateTimeFormatBound));
}

bool dateTimeFormatToParts(void* PR_NULLABLE, PrJsCall* call) {
    DateTimeFormatObject* format = static_cast<DateTimeFormatObject*>(intlThis(call, &kDateTimeFormatClass,
        "Intl.DateTimeFormat.prototype.formatToParts"));
    return format != nullptr && formatMoment(call, *format, prJsCallArg(call, 0), true);
}

// formatRange and formatRangeToParts (ECMA-402 #sec-intl.datetimeformat.prototype.formatRange).
template <bool ToParts>
bool dateTimeFormatRange(void* PR_NULLABLE, PrJsCall* call) {
    DateTimeFormatObject* format = static_cast<DateTimeFormatObject*>(intlThis(call, &kDateTimeFormatClass,
        ToParts ? "Intl.DateTimeFormat.prototype.formatRangeToParts" : "Intl.DateTimeFormat.prototype.formatRange"));
    if (format == nullptr)
        return false;
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsValue start = prJsCallArg(call, 0);
    PrJsValue end = prJsCallArg(call, 1);
    if (prJsValueIsUndefined(start) || prJsValueIsUndefined(end))
        return intlThrow(realm, PrJsErrorKind_TypeError, "startDate and endDate are required");
    // Both convert before either is clipped.
    double x = 0;
    double y = 0;
    if (!prJsValueToNumber(realm, start, &x) || !prJsValueToNumber(realm, end, &y))
        return false;
    if (!clipTime(realm, x, &x) || !clipTime(realm, y, &y))
        return false;
    PrIntlFormatted formatted = {};
    prIntlDateTimeFormatAppendRange(format->format, x, y, &formatted);
    bool ok = intlReturnFormatted(call, formatted, ToParts, true);
    prIntlFormattedReset(&formatted);
    return ok;
}

bool dateTimeFormatResolvedOptions(void* PR_NULLABLE, PrJsCall* call) {
    PrJsValue object = prJsUndefined();
    DateTimeFormatObject* format = unwrapThis(call, "Intl.DateTimeFormat.prototype.resolvedOptions", &object);
    if (format == nullptr)
        return false;
    PrJsRealm* realm = prJsCallRealm(call);
    const PrIntlDateTimeFormatOptions& o = *prIntlDateTimeFormatOptions(format->format);
    PrJsObject* result = intlObject(realm);
    auto string = [&](PrStringView name, PrStringView text) { intlDefineString(realm, result, name, text); };
    string("locale", prRawStringView(&format->tag));
    string("calendar", prCalendarType(o.calendar));
    string("numberingSystem", prNumberingSystemType(o.numbering));
    string("timeZone", prRawStringView(&format->timeZone));
    if (o.hourCycle != PrHourCycle_None) {
        string("hourCycle", kHourCycles[o.hourCycle - PrHourCycle_H11]);
        bool twelve = o.hourCycle == PrHourCycle_H11 || o.hourCycle == PrHourCycle_H12;
        intlDefine(realm, result, "hour12", prJsBool(twelve));
    }
    static const char* const kTextNames[] = {"", "narrow", "short", "long"};
    static const char* const kNumericNames[] = {"", "numeric", "2-digit"};
    static const char* const kMonthNames[] = {"", "numeric", "2-digit", "narrow", "short", "long"};
    if (o.dateStyle == PrIntlDateStyle_None && o.timeStyle == PrIntlDateStyle_None) {
        if (o.weekday)
            string("weekday", kTextNames[o.weekday]);
        if (o.era)
            string("era", kTextNames[o.era]);
        if (o.year)
            string("year", kNumericNames[o.year]);
        if (o.month)
            string("month", kMonthNames[o.month]);
        if (o.day)
            string("day", kNumericNames[o.day]);
        if (o.dayPeriod)
            string("dayPeriod", kTextNames[o.dayPeriod]);
        if (o.hour)
            string("hour", kNumericNames[o.hour]);
        if (o.minute)
            string("minute", kNumericNames[o.minute]);
        if (o.second)
            string("second", kNumericNames[o.second]);
        if (o.fractionalSecondDigits)
            intlDefine(realm, result, "fractionalSecondDigits", prJsNumber(o.fractionalSecondDigits));
        if (o.timeZoneName)
            string("timeZoneName", kZoneNames[o.timeZoneName - 1]);
    } else {
        if (o.dateStyle)
            string("dateStyle", kStyles[o.dateStyle - 1]);
        if (o.timeStyle)
            string("timeStyle", kStyles[o.timeStyle - 1]);
    }
    return prJsCallReturn(call, prJsObjectValue(result));
}

constexpr PrJsMember kDateTimeFormatMembers[] = {
    intlGetter("format", dateTimeFormatFormat),
    intlMethod("formatToParts", 1, dateTimeFormatToParts),
    intlMethod("formatRange", 2, dateTimeFormatRange<false>),
    intlMethod("formatRangeToParts", 2, dateTimeFormatRange<true>),
    intlMethod("resolvedOptions", 0, dateTimeFormatResolvedOptions),
};

// ---------------------------------------------------------------------------------------------------------------------
// Date's toLocaleString methods (ECMA-402 #sup-date.prototype.tolocalestring), by the context: the fields that each
// requires and has by default.

// The methods that dateToLocale replaces, and the fields of each.
enum {
    DateMethod_String,
    DateMethod_Date,
    DateMethod_Time,
    DateMethod_Count,
};
typedef uint32_t DateMethod;
constexpr const char* kDateMethods[] = {"toLocaleString", "toLocaleDateString", "toLocaleTimeString"};
constexpr Fields kRequired[] = {Fields_Any, Fields_Date, Fields_Time};
constexpr Fields kDefaults[] = {Fields_All, Fields_Date, Fields_Time};

bool dateToLocale(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    uint32_t method = uint32_t(uintptr_t(context));
    double time = 0;
    if (!prJsValueDateTime(prJsCallThis(call), &time)) {
        return intlThrow(realm, PrJsErrorKind_TypeError, "Date.prototype.", kDateMethods[method],
            " called on an object that is not a Date");
    }
    if (prF64IsNan(time))
        return intlReturnText(call, "Invalid Date");
    DateTimeFormatObject format = {};
    bool ok = dateTimeFormatInit(realm, prJsCallArg(call, 0), prJsCallArg(call, 1), kRequired[method],
        kDefaults[method], &format);
    if (ok) {
        PrIntlFormatted formatted = {};
        prIntlDateTimeFormatAppend(format.format, time, &formatted);
        intlReturnText(call, prTextBufferView(&formatted.text));
        prIntlFormattedReset(&formatted);
    }
    dateTimeFormatReset(&format);
    return ok;
}

} // namespace

void intlBindDates(PrJsRealm* realm, IntlRealm* data, PrJsObject* intl) {
    intlDefineClass(realm, data, intl, prJsRealmObjectPrototype(realm), {
        .id = IntlClass_DateTimeFormat,
        .name = "DateTimeFormat",
        .hostClass = &kDateTimeFormatClass,
        .members = kDateTimeFormatMembers,
        .memberCount = countOf(kDateTimeFormatMembers),
        .construct = dateTimeFormatConstruct,
        .length = 0,
    });
    // Date's toLocaleString, toLocaleDateString and toLocaleTimeString format with a DateTimeFormat of the arguments.
    for (uint32_t i = 0; i < DateMethod_Count; ++i) {
        intlReplaceMethod(realm, "Date", kDateMethods[i], 0, dateToLocale, reinterpret_cast<void*>(uintptr_t(i)),
            prJsUndefined());
    }
}

} // namespace pr_impl
