// JavaScript binding of ECMA-402's Intl: the namespace, and Intl.Locale; each other service is a file's of its own.
// Locale identifiers are lib/locale's (pr/locale_id.h), and the binding converts JS values and reads options in the
// order that ECMA-402 reads them.
//
// ECMA-402 - https://tc39.es/ecma402/

#include "pr/intl_js.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/count_of.h"
#include "pr/intl.h"
#include "pr/intl_calendar.h"
#include "pr/intl_collation.h"
#include "pr/intl_currency.h"
#include "pr/intl_number.h"
#include "pr/intl_region.h"
#include "pr/intl_time_zone.h"
#include "pr/intl_unit.h"
#include "pr/js_class.h"
#include "pr/locale_id.h"
#include "pr/locale_preferences.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/sort.h"
#include "pr/text_buffer.h"
#include "pr/time_zone.h"

#include "intl/js/src/intl_js_collator.h"
#include "intl/js/src/intl_js_date.h"
#include "intl/js/src/intl_js_display.h"
#include "intl/js/src/intl_js_duration.h"
#include "intl/js/src/intl_js_list.h"
#include "intl/js/src/intl_js_number.h"
#include "intl/js/src/intl_js_segmenter.h"

namespace pr_impl {

namespace {

IntlLocaleObject* PR_NULLABLE localeThis(PrJsCall* call, PrStringView method) {
    return static_cast<IntlLocaleObject*>(intlThis(call, &kIntlLocaleClass, method));
}

// Returns a new Intl.Locale of the canonical identifier `tag`, which it takes, inheriting `prototype`.
PrJsValue newLocale(PrJsRealm* realm, PrRawString tag, PrJsObject* prototype) {
    IntlLocaleObject* locale = alloc<IntlLocaleObject>();
    *locale = {tag};
    return prJsObjectValue(intlWrap(realm, IntlClass_Locale, &kIntlLocaleClass, locale, prototype));
}

// Intl.getCanonicalLocales (ECMA-402 #sec-intl.getcanonicallocales)
bool getCanonicalLocales(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    IntlLocaleList list = {};
    bool ok = intlCanonicalizeLocaleList(realm, prJsCallArg(call, 0), &list) &&
        prJsCallReturn(call, intlStringArray(realm, list.views.span()));
    intlLocaleListReset(&list);
    return ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// Locale (ECMA-402 #locale-objects)

// The keywords that Intl.Locale's options set (ECMA-402 #sec-intl-locale-constructor), in the order that it reads them.
enum {
    LocaleKeyword_Calendar,
    LocaleKeyword_Collation,
    LocaleKeyword_FirstDayOfWeek,
    LocaleKeyword_HourCycle,
    LocaleKeyword_CaseFirst,
    LocaleKeyword_Numeric,
    LocaleKeyword_NumberingSystem,
    LocaleKeyword_Count,
};
typedef uint32_t LocaleKeyword;

// The option and the -u- key of each keyword.
constexpr const char* kKeywordOptions[] = {
    "calendar", "collation", "firstDayOfWeek", "hourCycle", "caseFirst", "numeric", "numberingSystem",
};
constexpr const char* kKeywordKeys[] = {"ca", "co", "fw", "hc", "kf", "kn", "nu"};
static_assert(countOf(kKeywordOptions) == LocaleKeyword_Count && countOf(kKeywordKeys) == LocaleKeyword_Count);

constexpr const char* kHourCycles[] = {"h11", "h12", "h23", "h24"};
constexpr const char* kCaseFirsts[] = {"upper", "lower", "false"};

// Returns the weekday that a firstDayOfWeek option names by its number, 0 or 7 for Sunday (ECMA-402
// #sec-weekdaytostring), or the option itself.
PrStringView weekdayType(PrStringView value) {
    constexpr const char* kWeekdays[] = {"sun", "mon", "tue", "wed", "thu", "fri", "sat", "sun"};
    if (value.size == 1 && value.data[0] >= '0' && value.data[0] <= '7')
        return kWeekdays[value.data[0] - '0'];
    return value;
}

// Returns true if `variants` is variant subtags joined by hyphens, none of them twice whatever its case.
bool validVariants(PrStringView variants) {
    RawArray<PrStringView> seen = {};
    bool ok = variants.size > 0;
    size_t start = 0;
    while (ok && start <= variants.size) {
        size_t end = start;
        while (end < variants.size && variants.data[end] != '-')
            ++end;
        PrStringView variant = {variants.data + start, end - start};
        ok = prLocaleIdIsVariantSubtag(variant);
        for (PrStringView other : seen.span())
            ok = ok && !prAsciiEqualsFold(other, variant);
        seen.push(variant);
        start = end + 1;
    }
    seen.reset();
    return ok;
}

// Reads the parts of a language identifier that Intl.Locale's options replace (ECMA-402 #sec-updatelanguageid), each
// checked as it is read. A part that is not given stays null in `changes`.
bool readLanguageOptions(PrJsRealm* realm, PrJsValue options, PrLocaleIdChanges* changes) {
    PrStringView value = {};
    bool given = false;
    if (!intlStringOption(realm, options, "language", {}, &value, &given))
        return false;
    if (given && !prLocaleIdIsLanguageSubtag(value))
        return intlInvalidOption(realm, "language", value);
    changes->language = given ? value : PrStringView{};
    if (!intlStringOption(realm, options, "script", {}, &value, &given))
        return false;
    if (given && !prLocaleIdIsScriptSubtag(value))
        return intlInvalidOption(realm, "script", value);
    changes->script = given ? value : PrStringView{};
    if (!intlStringOption(realm, options, "region", {}, &value, &given))
        return false;
    if (given && !prLocaleIdIsRegionSubtag(value))
        return intlInvalidOption(realm, "region", value);
    changes->region = given ? value : PrStringView{};
    if (!intlStringOption(realm, options, "variants", {}, &value, &given))
        return false;
    if (given) {
        if (!validVariants(value))
            return intlInvalidOption(realm, "variants", value);
        changes->variants = value;
    }
    return true;
}

// Reads the keywords that Intl.Locale's options set into `values`, each checked as it is read. A keyword that is not
// given stays null.
bool readKeywordOptions(PrJsRealm* realm, PrJsValue options, PrStringView (&values)[LocaleKeyword_Count]) {
    for (LocaleKeyword keyword = 0; keyword < LocaleKeyword_Count; ++keyword) {
        PrStringView name = kKeywordOptions[keyword];
        PrStringView value = {};
        bool given = false;
        bool ok = true;
        if (keyword == LocaleKeyword_Numeric) {
            bool numeric = false;
            ok = intlBooleanOption(realm, options, name, &numeric, &given);
            value = numeric ? "true" : "false";
        } else if (keyword == LocaleKeyword_HourCycle) {
            ok = intlStringOption(realm, options, name, kHourCycles, &value, &given);
        } else if (keyword == LocaleKeyword_CaseFirst) {
            ok = intlStringOption(realm, options, name, kCaseFirsts, &value, &given);
        } else {
            ok = intlStringOption(realm, options, name, {}, &value, &given);
            if (ok && given && keyword == LocaleKeyword_FirstDayOfWeek)
                value = weekdayType(value);
            if (ok && given && !prLocaleIdIsKeywordValue(value))
                return intlInvalidOption(realm, name, value);
        }
        if (!ok)
            return false;
        values[keyword] = given ? value : PrStringView{};
    }
    return true;
}

// new Intl.Locale(tag, options) (ECMA-402 #sec-intl-locale-constructor)
bool localeConstruct(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return intlThrow(realm, PrJsErrorKind_TypeError, "Intl.Locale is called without new");
    PrJsObject* prototype = nullptr;
    if (!intlPrototypeFrom(call, IntlClass_Locale, &prototype))
        return false;
    PrJsValue tagValue = prJsCallArg(call, 0);
    PrStringView tag = {};
    if (IntlLocaleObject* locale = static_cast<IntlLocaleObject*>(prJsValueHandle(tagValue, &kIntlLocaleClass)))
        tag = prRawStringView(&locale->tag);
    else if (!prJsValueIsString(tagValue) && prJsValueObject(tagValue) == nullptr)
        return intlThrow(realm, PrJsErrorKind_TypeError, "The tag of an Intl.Locale is a string or an object");
    else if (!prJsValueToString(realm, tagValue, &tag))
        return false;
    PrJsValue options = prJsUndefined();
    if (!intlCoerceOptions(realm, prJsCallArg(call, 1), &options))
        return false;

    PrTextBuffer canonical = {};
    PrTextBuffer changed = {};
    PrLocaleIdChanges changes = {};
    PrStringView values[LocaleKeyword_Count] = {};
    PrLocaleIdChange keywords[LocaleKeyword_Count] = {};
    bool ok = prLocaleIdCanonicalize(tag, &canonical);
    if (!ok)
        intlThrow(realm, PrJsErrorKind_RangeError, "Incorrect locale information provided: ", tag);
    ok = ok && readLanguageOptions(realm, options, &changes) && readKeywordOptions(realm, options, values);
    if (ok) {
        for (uint32_t keyword = 0; keyword < LocaleKeyword_Count; ++keyword) {
            if (values[keyword].data != nullptr)
                keywords[changes.keywordCount++] = {kKeywordKeys[keyword], values[keyword]};
        }
        changes.keywords = keywords;
        ok = prLocaleIdChange(prTextBufferView(&canonical), &changes, &changed);
        if (!ok)
            intlThrow(realm, PrJsErrorKind_RangeError, "Incorrect locale information provided");
    }
    prTextBufferReset(&canonical);
    if (!ok) {
        prTextBufferReset(&changed);
        return false;
    }
    return prJsCallReturn(call, newLocale(realm, prTextBufferTake(&changed), prototype));
}

// The parts of a locale that its getters read.
enum {
    LocalePart_BaseName,
    LocalePart_Language,
    LocalePart_Script,
    LocalePart_Region,
    LocalePart_Variants,
};
typedef int LocalePart;

template <LocalePart Part>
bool localePart(void* PR_NULLABLE, PrJsCall* call) {
    IntlLocaleObject* locale = localeThis(call, "Intl.Locale.prototype getter");
    if (locale == nullptr)
        return false;
    PrLocaleIdParts parts = prLocaleIdParts(prRawStringView(&locale->tag));
    PrStringView part = {};
    switch (Part) {
        case LocalePart_BaseName: part = parts.base; break;
        case LocalePart_Language: part = parts.language; break;
        case LocalePart_Script: part = parts.script; break;
        case LocalePart_Region: part = parts.region; break;
        case LocalePart_Variants: part = parts.variants; break;
        default: break;
    }
    // The language and base name are always present, and the other parts are undefined where the locale lacks them.
    if (part.size == 0 && Part != LocalePart_BaseName && Part != LocalePart_Language)
        return prJsCallReturn(call, prJsUndefined());
    return intlReturnText(call, part);
}

// The getters of the keywords: the value of the keyword, or undefined where the locale lacks it. A keyword written
// without a value has the empty string, and numeric is whether -u-kn is true.
template <LocaleKeyword Keyword>
bool localeKeyword(void* PR_NULLABLE, PrJsCall* call) {
    IntlLocaleObject* locale = localeThis(call, "Intl.Locale.prototype getter");
    if (locale == nullptr)
        return false;
    PrStringView value = {};
    bool present = prLocaleIdKeyword(prRawStringView(&locale->tag), kKeywordKeys[Keyword], &value);
    if (Keyword == LocaleKeyword_Numeric)
        return prJsCallReturn(call, prJsBool(present && (value.size == 0 || value == "true")));
    if (!present)
        return prJsCallReturn(call, prJsUndefined());
    return intlReturnText(call, value.size > 0 ? value : PrStringView(""));
}

bool localeToString(void* PR_NULLABLE, PrJsCall* call) {
    IntlLocaleObject* locale = localeThis(call, "Intl.Locale.prototype.toString");
    return locale != nullptr && intlReturnText(call, prRawStringView(&locale->tag));
}

// Intl.Locale.prototype.maximize and minimize (ECMA-402 #sec-Intl.Locale.prototype.maximize): a new Intl.Locale with
// the likely subtags added, or removed.
template <bool Maximize>
bool localeLikely(void* PR_NULLABLE, PrJsCall* call) {
    IntlLocaleObject* locale = localeThis(call, Maximize ? "Intl.Locale.prototype.maximize" : "Intl.Locale.prototype.minimize");
    if (locale == nullptr)
        return false;
    PrTextBuffer out = {};
    if (Maximize)
        prLocaleIdMaximize(prRawStringView(&locale->tag), &out);
    else
        prLocaleIdMinimize(prRawStringView(&locale->tag), &out);
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsObject* prototype = prJsValueObject(intlRealm(realm)->prototypes[IntlClass_Locale]);
    return prJsCallReturn(call, newLocale(realm, prTextBufferTake(&out), prototype));
}

// The information of a locale (Intl Locale Info, ECMA-402 #sec-intl-locale-info): a keyword's value where the locale
// has one, else what the locale's data gives.

// The most values that a list of a locale's information holds.
constexpr uint32_t kLocaleInfoMax = 32;

// Returns the call's result as an array of the keyword `key`'s value, and true, where the locale has the keyword. A
// keyword written without a value has the empty string, as its getter does.
bool keywordArray(PrJsCall* call, PrStringView id, PrStringView key) {
    PrStringView value = {};
    if (!prLocaleIdKeyword(id, key, &value))
        return false;
    if (value.size == 0)
        value = "";
    return prJsCallReturn(call, intlStringArray(prJsCallRealm(call), Span<const PrStringView>{&value, 1}));
}

bool returnStrings(PrJsCall* call, Span<const PrStringView> strings) {
    return prJsCallReturn(call, intlStringArray(prJsCallRealm(call), strings));
}

// Sorts the strings in code unit order.
void sortStrings(Span<PrStringView> strings) {
    sortItems(strings, [](PrStringView a, PrStringView b) {
        return prStringCompare(a, b) < 0;
    });
}

// Intl.Locale.prototype.getCalendars (#sec-Intl.Locale.prototype.getCalendars): the calendars that the locale's region
// prefers, among those that lib/intl computes (prIntlCalendarAvailable).
bool localeCalendars(void* PR_NULLABLE, PrJsCall* call) {
    IntlLocaleObject* locale = localeThis(call, "Intl.Locale.prototype.getCalendars");
    if (locale == nullptr)
        return false;
    PrStringView id = prRawStringView(&locale->tag);
    if (keywordArray(call, id, "ca"))
        return true;
    PrLocalePreferences preferences = prLocalePreferencesFromId(id);
    PrCalendar calendars[kLocaleInfoMax];
    uint32_t count = prIntlRegionCalendars(prLocalePreferencesRegion(id, &preferences), calendars, kLocaleInfoMax);
    count = count < kLocaleInfoMax ? count : kLocaleInfoMax;
    // A calendar that lib/intl does not compute is the one that it formats in its place, once.
    PrStringView types[kLocaleInfoMax];
    uint32_t listed = 0;
    for (uint32_t i = 0; i < count; ++i) {
        PrStringView type = prCalendarType(prIntlCalendarAvailable(calendars[i]));
        bool seen = false;
        for (uint32_t j = 0; j < listed; ++j)
            seen = seen || types[j] == type;
        if (!seen)
            types[listed++] = type;
    }
    return returnStrings(call, Span<const PrStringView>{types, listed});
}

// Intl.Locale.prototype.getCollations (#sec-Intl.Locale.prototype.getCollations): the collations of the locale's data,
// sorted.
bool localeCollations(void* PR_NULLABLE, PrJsCall* call) {
    IntlLocaleObject* locale = localeThis(call, "Intl.Locale.prototype.getCollations");
    if (locale == nullptr)
        return false;
    PrStringView id = prRawStringView(&locale->tag);
    if (keywordArray(call, id, "co"))
        return true;
    PrCollation collations[kLocaleInfoMax];
    uint32_t count = prIntlLocaleCollations(prIntlLocaleFromId(prLocaleIdParts(id).base), collations, kLocaleInfoMax);
    count = count < kLocaleInfoMax ? count : kLocaleInfoMax;
    PrStringView types[kLocaleInfoMax];
    for (uint32_t i = 0; i < count; ++i)
        types[i] = prCollationType(collations[i]);
    sortStrings(Span<PrStringView>{types, count});
    return returnStrings(call, Span<const PrStringView>{types, count});
}

// Intl.Locale.prototype.getHourCycles (#sec-Intl.Locale.prototype.getHourCycles): the hour cycle that the locale's
// language keeps in its region.
bool localeHourCycles(void* PR_NULLABLE, PrJsCall* call) {
    static const char* const kNames[] = {"", "h11", "h12", "h23", "h24"};
    IntlLocaleObject* locale = localeThis(call, "Intl.Locale.prototype.getHourCycles");
    if (locale == nullptr)
        return false;
    PrStringView id = prRawStringView(&locale->tag);
    if (keywordArray(call, id, "hc"))
        return true;
    PrLocalePreferences preferences = prLocalePreferencesFromId(id);
    PrHourCycle cycle = prIntlRegionHourCycles(prLocalePreferencesRegion(id, &preferences),
        prLocaleLanguage(prLocaleFromId(id))).preferred;
    PrStringView name = kNames[cycle < countOf(kNames) ? cycle : 0];
    return returnStrings(call, Span<const PrStringView>{&name, 1});
}

// Intl.Locale.prototype.getNumberingSystems (#sec-Intl.Locale.prototype.getNumberingSystems): the locale's default
// numbering system.
bool localeNumberingSystems(void* PR_NULLABLE, PrJsCall* call) {
    IntlLocaleObject* locale = localeThis(call, "Intl.Locale.prototype.getNumberingSystems");
    if (locale == nullptr)
        return false;
    PrStringView id = prRawStringView(&locale->tag);
    if (keywordArray(call, id, "nu"))
        return true;
    PrNumberingSystem numbering = prIntlNumberingSystem(prIntlLocaleFromId(prLocaleIdParts(id).base),
        PrNumberingSystem_None);
    PrStringView name = prNumberingSystemType(numbering);
    return returnStrings(call, Span<const PrStringView>{&name, 1});
}

// Intl.Locale.prototype.getTimeZones (#sec-Intl.Locale.prototype.getTimeZones): the zones of the locale's region
// subtag, sorted, which are none for a region of no zones, or undefined for a locale without one.
bool localeTimeZones(void* PR_NULLABLE, PrJsCall* call) {
    IntlLocaleObject* locale = localeThis(call, "Intl.Locale.prototype.getTimeZones");
    if (locale == nullptr)
        return false;
    PrStringView subtag = prLocaleIdParts(prRawStringView(&locale->tag)).region;
    if (subtag.size == 0)
        return prJsCallReturn(call, prJsUndefined());
    // A region that the module does not know has no zones.
    PrRegion region = prRegionFromSubtag(subtag);
    RawArray<PrStringView> names = {};
    for (uint32_t zone = 0; region != PrRegion_None && zone < prTimeZoneCount(); ++zone) {
        if (prIntlTimeZoneRegion(PrTimeZone(zone)) == region)
            names.push(prTimeZoneName(PrTimeZone(zone)));
    }
    bool ok = returnStrings(call, names.span());
    names.reset();
    return ok;
}

// Intl.Locale.prototype.getTextInfo (#sec-Intl.Locale.prototype.getTextInfo): the direction of the locale's script, or
// of its likely script, which is absent where the script's direction is unknown.
bool localeTextInfo(void* PR_NULLABLE, PrJsCall* call) {
    IntlLocaleObject* locale = localeThis(call, "Intl.Locale.prototype.getTextInfo");
    if (locale == nullptr)
        return false;
    PrStringView id = prRawStringView(&locale->tag);
    PrTextBuffer likely = {};
    PrStringView script = prLocaleIdParts(id).script;
    if (script.size == 0) {
        prLocaleIdMaximize(id, &likely);
        script = prLocaleIdParts(prTextBufferView(&likely)).script;
    }
    PrScriptDirection direction = PrScriptDirection_Unknown;
    if (script.size > 0)
        direction = prScriptDirection(prScriptFromCode(script));
    prTextBufferReset(&likely);
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsObject* info = intlObject(realm);
    if (direction != PrScriptDirection_Unknown)
        intlDefineString(realm, info, "direction", direction == PrScriptDirection_RightToLeft ? "rtl" : "ltr");
    return prJsCallReturn(call, prJsObjectValue(info));
}

// Returns a weekday as Intl Locale Info numbers it: Monday 1 through Sunday 7.
uint32_t weekdayNumber(PrDateTimeWeekday day) {
    return day == PrDateTimeWeekday_Sunday ? 7 : day;
}

// Intl.Locale.prototype.getWeekInfo (#sec-Intl.Locale.prototype.getWeekInfo): the first day of the locale's week, its
// -u-fw where it has one, and the days of its weekend, sorted.
bool localeWeekInfo(void* PR_NULLABLE, PrJsCall* call) {
    IntlLocaleObject* locale = localeThis(call, "Intl.Locale.prototype.getWeekInfo");
    if (locale == nullptr)
        return false;
    PrStringView id = prRawStringView(&locale->tag);
    PrLocalePreferences preferences = prLocalePreferencesFromId(id);
    PrIntlWeek week = prIntlRegionWeek(prLocalePreferencesRegion(id, &preferences));
    PrDateTimeWeekday first = week.firstDay;
    if (preferences.firstDay != 0)
        first = PrDateTimeWeekday(preferences.firstDay - 1);
    bool weekend[8] = {};
    for (uint32_t day = week.weekendStart;; day = (day + 1) % 7) {
        weekend[weekdayNumber(PrDateTimeWeekday(day))] = true;
        if (day == week.weekendEnd)
            break;
    }
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsObject* days = prJsObjectCreateArray(realm);
    for (uint32_t number = 1; number <= 7; ++number) {
        if (weekend[number])
            prJsArrayPush(days, prJsNumber(number));
    }
    PrJsObject* info = intlObject(realm);
    intlDefine(realm, info, "firstDay", prJsNumber(weekdayNumber(first)));
    intlDefine(realm, info, "weekend", prJsObjectValue(days));
    return prJsCallReturn(call, prJsObjectValue(info));
}

constexpr PrJsMember kLocaleMembers[] = {
    intlMethod("toString", 0, localeToString),
    intlMethod("toJSON", 0, localeToString),
    intlMethod("maximize", 0, localeLikely<true>),
    intlMethod("minimize", 0, localeLikely<false>),
    intlMethod("getCalendars", 0, localeCalendars),
    intlMethod("getCollations", 0, localeCollations),
    intlMethod("getHourCycles", 0, localeHourCycles),
    intlMethod("getNumberingSystems", 0, localeNumberingSystems),
    intlMethod("getTimeZones", 0, localeTimeZones),
    intlMethod("getTextInfo", 0, localeTextInfo),
    intlMethod("getWeekInfo", 0, localeWeekInfo),
    intlGetter("baseName", localePart<LocalePart_BaseName>),
    intlGetter("calendar", localeKeyword<LocaleKeyword_Calendar>),
    intlGetter("caseFirst", localeKeyword<LocaleKeyword_CaseFirst>),
    intlGetter("collation", localeKeyword<LocaleKeyword_Collation>),
    intlGetter("firstDayOfWeek", localeKeyword<LocaleKeyword_FirstDayOfWeek>),
    intlGetter("hourCycle", localeKeyword<LocaleKeyword_HourCycle>),
    intlGetter("numeric", localeKeyword<LocaleKeyword_Numeric>),
    intlGetter("numberingSystem", localeKeyword<LocaleKeyword_NumberingSystem>),
    intlGetter("language", localePart<LocalePart_Language>),
    intlGetter("script", localePart<LocalePart_Script>),
    intlGetter("region", localePart<LocalePart_Region>),
    intlGetter("variants", localePart<LocalePart_Variants>),
};

// ---------------------------------------------------------------------------------------------------------------------
// Intl (ECMA-402 #intl-object)

// Intl.supportedValuesOf (ECMA-402 #sec-intl.supportedvaluesof): the values of a key that the implementation supports,
// sorted. The calendars, collations and numbering systems are their types as BCP 47 writes them.
bool supportedValuesOf(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrStringView key = {};
    if (!prJsValueToString(realm, prJsCallArg(call, 0), &key))
        return false;
    RawArray<PrStringView> values = {};
    if (key == "calendar") {
        for (uint32_t calendar = PrCalendar_None + 1; calendar < PrCalendar_Count; ++calendar) {
            if (prIntlCalendarIsAvailable(PrCalendar(calendar)))
                values.push(prCalendarType(PrCalendar(calendar)));
        }
    } else if (key == "collation") {
        PrCollation collations[PrCollation_Count];
        uint32_t count = prIntlCollations(collations, PrCollation_Count);
        for (uint32_t i = 0; i < count; ++i)
            values.push(prCollationType(collations[i]));
    } else if (key == "currency") {
        for (uint32_t i = 0; i < prIntlCurrencyCount(); ++i)
            values.push(prIntlCurrencyCode(i));
    } else if (key == "numberingSystem") {
        for (uint32_t numbering = PrNumberingSystem_None + 1; numbering < PrNumberingSystem_Count; ++numbering) {
            if (prIntlNumberingSystemIsNumeric(PrNumberingSystem(numbering)))
                values.push(prNumberingSystemType(PrNumberingSystem(numbering)));
        }
    } else if (key == "timeZone") {
        for (uint32_t zone = 0; zone < prTimeZoneCount(); ++zone)
            values.push(prTimeZoneName(PrTimeZone(zone)));
    } else if (key == "unit") {
        for (uint32_t unit = PrIntlUnit_None + 1; unit < PrIntlUnit_Count; ++unit)
            values.push(prIntlUnitName(PrIntlUnit(unit)));
    } else {
        return intlThrow(realm, PrJsErrorKind_RangeError, "Invalid key : ", key);
    }
    sortStrings(values.span());
    bool ok = returnStrings(call, values.span());
    values.reset();
    return ok;
}

constexpr PrJsMember kIntlMembers[] = {
    intlMethod("getCanonicalLocales", 1, getCanonicalLocales),
    intlMethod("supportedValuesOf", 1, supportedValuesOf),
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prIntlJsBind(PrJsRealm* realm) {
    PR_ASSERT(intlRealm(realm) == nullptr);
    PrJsHeap* heap = prJsRealmHeap(realm);
    uint32_t scope = prJsScopeBegin(heap);
    IntlRealm* data = intlRealmCreate(realm);

    PrJsObject* objectPrototype = prJsRealmObjectPrototype(realm);
    PrJsObject* intl = prJsObjectCreateInheriting(heap, objectPrototype);
    prJsObjectDefineSymbol(heap, intl, PrJsWellKnownSymbol_ToStringTag, prJsString(heap, "Intl"),
        PrJsAttribute_Configurable);
    prJsObjectDefineMembers(realm, intl, kIntlMembers, countOf(kIntlMembers), nullptr);
    intlDefineClass(realm, data, intl, objectPrototype, {
        .id = IntlClass_Locale,
        .name = "Locale",
        .hostClass = &kIntlLocaleClass,
        .members = kLocaleMembers,
        .memberCount = countOf(kLocaleMembers),
        .construct = localeConstruct,
        .length = 1,
    });
    intlBindNumbers(realm, data, intl);
    intlBindDates(realm, data, intl);
    intlBindRelativeTimes(realm, data, intl);
    intlBindLists(realm, data, intl);
    intlBindCollators(realm, data, intl);
    intlBindCases(realm);
    intlBindDisplayNames(realm, data, intl);
    intlBindSegmenters(realm, data, intl);
    intlBindDurations(realm, data, intl);
    prJsObjectDefine(heap, prJsRealmGlobal(realm), "Intl", prJsObjectValue(intl), PrJsAttribute_Hidden);
    prJsScopeEnd(heap, scope);
}

void prIntlJsSetLanguages(PrJsHeap* heap, PrStringView languages) {
    intlSetLanguages(heap, languages);
}
