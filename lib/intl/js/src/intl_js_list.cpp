// JavaScript binding of ECMA-402's Intl.ListFormat, over lib/intl's list formats (pr/intl_list_format.h), and of
// Intl.RelativeTimeFormat, over lib/intl's relative time formats (pr/intl_relative_time_format.h).
//
// ECMA-402 - https://tc39.es/ecma402/#listformat-objects

#include "intl/js/src/intl_js_list.h"

#include "pr/alloc.h"
#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/intl_list_format.h"
#include "pr/intl_relative_time_format.h"
#include "pr/locale_id.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/text_buffer.h"

namespace pr_impl {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// ListFormat (ECMA-402 #listformat-objects)

constexpr const char* kListTypes[] = {"conjunction", "disjunction", "unit"};
constexpr const char* kListStyles[] = {"long", "short", "narrow"};

// A ListFormat: its locale's tag, and its format.
struct ListFormat {
    PrRawString tag;
    PrIntlListFormat* PR_NULLABLE format;
};

constexpr PrJsHostClass kListFormatClass = {
    .name = "Intl.ListFormat",
    .releaseFn = [](void* handle) {
        ListFormat* format = static_cast<ListFormat*>(handle);
        prRawStringReset(&format->tag);
        prIntlListFormatDestroy(format->format);
        prMemoryFree(format);
    },
};

ListFormat* PR_NULLABLE listFormatThis(PrJsCall* call, PrStringView method) {
    return static_cast<ListFormat*>(intlThis(call, &kListFormatClass, method));
}

// Intl.ListFormat (ECMA-402 #sec-Intl.ListFormat): the options, in their order, and a locale with no keys.
bool listFormatConstruct(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return intlThrow(realm, PrJsErrorKind_TypeError, "Intl.ListFormat is called without new");
    PrJsObject* prototype = nullptr;
    if (!intlPrototypeFrom(call, IntlClass_ListFormat, &prototype))
        return false;
    IntlLocaleList list = {};
    PrJsValue options = prJsUndefined();
    uint32_t matcher = 1;
    uint32_t type = 0;
    uint32_t style = 0;
    bool ok = intlCanonicalizeLocaleList(realm, prJsCallArg(call, 0), &list) &&
        intlOptionsObject(realm, prJsCallArg(call, 1), &options) &&
        intlEnumOption(realm, options, "localeMatcher", kIntlLocaleMatchers, 1, &matcher) &&
        intlEnumOption(realm, options, "type", kListTypes, 0, &type) &&
        intlEnumOption(realm, options, "style", kListStyles, 0, &style);
    if (ok) {
        PrIntlLocale locale =
            prIntlLocaleLookup(list.views.data, list.views.count, intlDefaultLocale(prJsRealmHeap(realm))).locale;
        PrIntlListFormatOptions o = {.type = PrIntlListType(type), .style = PrIntlListStyle(style)};
        ListFormat* format = alloc<ListFormat>();
        *format = {.tag = prRawStringCopy(prIntlLocaleTag(locale)), .format = prIntlListFormatCreate(locale, &o)};
        prJsCallReturn(call, prJsObjectValue(intlWrap(realm, IntlClass_ListFormat, &kListFormatClass, format,
            prototype)));
    }
    intlLocaleListReset(&list);
    return ok;
}

// The strings of an iterable as StringListFromIterable reads them (ECMA-402 #sec-createstringlistfromiterable).
struct StringList {
    PrJsRealm* realm;
    RawArray<PrStringView> items;   // the scope holds each string
};

// Takes the next value of the iterable, which must be a string, or throws a TypeError, which closes the iterator.
bool takeString(void* PR_NULLABLE context, PrJsValue value) {
    StringList* list = static_cast<StringList*>(context);
    if (!prJsValueIsString(value))
        return intlThrow(list->realm, PrJsErrorKind_TypeError, "Iterable yielded a value that is not a string");
    prJsScopeKeep(prJsRealmHeap(list->realm), value);
    list->items.push(prJsStringView(value));
    return true;
}

// Reads the strings of an iterable: none for undefined.
bool stringList(PrJsRealm* realm, PrJsValue iterable, StringList* out) {
    if (prJsValueIsUndefined(iterable))
        return true;
    PrJsValue method = prJsUndefined();
    if (!prJsValueMethod(realm, iterable, PrJsWellKnownSymbol_Iterator, &method))
        return false;
    if (prJsValueIsUndefined(method))
        return intlThrow(realm, PrJsErrorKind_TypeError, "The list is not iterable");
    return prJsValueIterate(realm, iterable, method, takeString, out);
}

// format and formatToParts (ECMA-402 #sec-Intl.ListFormat.prototype.format).
template <bool ToParts>
bool listFormatFormat(void* PR_NULLABLE, PrJsCall* call) {
    ListFormat* format =
        listFormatThis(call, ToParts ? "Intl.ListFormat.prototype.formatToParts" : "Intl.ListFormat.prototype.format");
    if (format == nullptr)
        return false;
    StringList strings = {.realm = prJsCallRealm(call)};
    bool ok = stringList(strings.realm, prJsCallArg(call, 0), &strings);
    if (ok) {
        PrIntlFormatted formatted = {};
        prIntlListFormatAppend(format->format, strings.items.data, strings.items.count, &formatted);
        intlReturnFormatted(call, formatted, ToParts, false);
        prIntlFormattedReset(&formatted);
    }
    strings.items.reset();
    return ok;
}

bool listFormatResolvedOptions(void* PR_NULLABLE, PrJsCall* call) {
    ListFormat* format = listFormatThis(call, "Intl.ListFormat.prototype.resolvedOptions");
    if (format == nullptr)
        return false;
    PrJsRealm* realm = prJsCallRealm(call);
    const PrIntlListFormatOptions& o = *prIntlListFormatOptions(format->format);
    PrJsObject* result = intlObject(realm);
    intlDefineString(realm, result, "locale", prRawStringView(&format->tag));
    intlDefineString(realm, result, "type", kListTypes[o.type]);
    intlDefineString(realm, result, "style", kListStyles[o.style]);
    return prJsCallReturn(call, prJsObjectValue(result));
}

constexpr PrJsMember kListFormatMembers[] = {
    intlMethod("format", 1, listFormatFormat<false>),
    intlMethod("formatToParts", 1, listFormatFormat<true>),
    intlMethod("resolvedOptions", 0, listFormatResolvedOptions),
};

// ---------------------------------------------------------------------------------------------------------------------
// RelativeTimeFormat (ECMA-402 #relativetimeformat-objects)

constexpr const char* kRelativeStyles[] = {"long", "short", "narrow"};
constexpr const char* kNumerics[] = {"always", "auto"};

// A RelativeTimeFormat: its locale's tag, and its format.
struct RelativeTimeFormat {
    PrRawString tag;
    PrIntlRelativeTimeFormat* PR_NULLABLE format;
};

void relativeTimeFormatReset(RelativeTimeFormat* format) {
    prRawStringReset(&format->tag);
    prIntlRelativeTimeFormatDestroy(format->format);
    format->format = nullptr;
}

constexpr PrJsHostClass kRelativeTimeFormatClass = {
    .name = "Intl.RelativeTimeFormat",
    .releaseFn = [](void* handle) {
        relativeTimeFormatReset(static_cast<RelativeTimeFormat*>(handle));
        prMemoryFree(handle);
    },
};

RelativeTimeFormat* PR_NULLABLE relativeTimeFormatThis(PrJsCall* call, PrStringView method) {
    return static_cast<RelativeTimeFormat*>(intlThis(call, &kRelativeTimeFormatClass, method));
}

// Initializes a RelativeTimeFormat from its arguments (ECMA-402 #sec-InitializeRelativeTimeFormat).
bool relativeTimeFormatInit(PrJsRealm* realm, PrJsValue locales, PrJsValue optionsValue, RelativeTimeFormat* out) {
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
    PrIntlRelativeTimeFormatOptions o = {};
    PrIntlLocale locale = 0;
    if (ok)
        intlResolveNumbering(prJsRealmHeap(realm), list, hasNumbering ? numbering : PrStringView{}, &locale,
            &o.numbering, &out->tag);
    intlLocaleListReset(&list);
    uint32_t style = 0;
    uint32_t numeric = 0;
    ok = ok && intlEnumOption(realm, options, "style", kRelativeStyles, 0, &style) &&
        intlEnumOption(realm, options, "numeric", kNumerics, 0, &numeric);
    if (ok) {
        o.style = PrIntlRelativeStyle(style);
        o.numeric = PrIntlRelativeNumeric(numeric);
        out->format = prIntlRelativeTimeFormatCreate(locale, &o);
    }
    return ok;
}

// Intl.RelativeTimeFormat (ECMA-402 #sec-Intl.RelativeTimeFormat).
bool relativeTimeFormatConstruct(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return intlThrow(realm, PrJsErrorKind_TypeError, "Intl.RelativeTimeFormat is called without new");
    PrJsObject* prototype = nullptr;
    if (!intlPrototypeFrom(call, IntlClass_RelativeTimeFormat, &prototype))
        return false;
    RelativeTimeFormat* format = allocZeroed<RelativeTimeFormat>();
    if (!relativeTimeFormatInit(realm, prJsCallArg(call, 0), prJsCallArg(call, 1), format)) {
        kRelativeTimeFormatClass.releaseFn(format);
        return false;
    }
    return prJsCallReturn(call, prJsObjectValue(intlWrap(realm, IntlClass_RelativeTimeFormat,
        &kRelativeTimeFormatClass, format, prototype)));
}

// Reads the arguments of format and formatToParts: a finite number, and a unit, singular or plural (ECMA-402
// #sec-singularrelativetimeunit). Returns false with an exception pending for any other.
bool relativeArguments(PrJsCall* call, double* value, PrIntlTimeUnit* unit) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrStringView name = {};
    if (!prJsValueToNumber(realm, prJsCallArg(call, 0), value) || !prJsValueToString(realm, prJsCallArg(call, 1), &name))
        return false;
    if (!prF64IsFinite(*value))
        return intlThrow(realm, PrJsErrorKind_RangeError, "Invalid value");
    static const char* const kUnits[] = {"year", "quarter", "month", "week", "day", "hour", "minute", "second"};
    for (uint32_t i = 0; i < countOf(kUnits); ++i) {
        PrStringView singular = kUnits[i];
        bool plural = name.size == singular.size + 1 && name.data[singular.size] == 's' &&
            prStringSlice(name, 0, singular.size) == singular;
        if (name == singular || plural) {
            *unit = PrIntlTimeUnit(PrIntlTimeUnit_Year + i);
            return true;
        }
    }
    return intlInvalidOption(realm, "unit", name);
}

// format and formatToParts (ECMA-402 #sec-Intl.RelativeTimeFormat.prototype.format).
template <bool ToParts>
bool relativeTimeFormatFormat(void* PR_NULLABLE, PrJsCall* call) {
    RelativeTimeFormat* format = relativeTimeFormatThis(call,
        ToParts ? "Intl.RelativeTimeFormat.prototype.formatToParts" : "Intl.RelativeTimeFormat.prototype.format");
    double value = 0;
    PrIntlTimeUnit unit = PrIntlTimeUnit_None;
    if (format == nullptr || !relativeArguments(call, &value, &unit))
        return false;
    PrIntlFormatted formatted = {};
    prIntlRelativeTimeFormatAppend(format->format, value, unit, &formatted);
    bool ok = intlReturnFormatted(call, formatted, ToParts, false);
    prIntlFormattedReset(&formatted);
    return ok;
}

bool relativeTimeFormatResolvedOptions(void* PR_NULLABLE, PrJsCall* call) {
    RelativeTimeFormat* format = relativeTimeFormatThis(call, "Intl.RelativeTimeFormat.prototype.resolvedOptions");
    if (format == nullptr)
        return false;
    PrJsRealm* realm = prJsCallRealm(call);
    const PrIntlRelativeTimeFormatOptions& o = *prIntlRelativeTimeFormatOptions(format->format);
    PrJsObject* result = intlObject(realm);
    intlDefineString(realm, result, "locale", prRawStringView(&format->tag));
    intlDefineString(realm, result, "style", kRelativeStyles[o.style]);
    intlDefineString(realm, result, "numeric", kNumerics[o.numeric]);
    intlDefineString(realm, result, "numberingSystem", prNumberingSystemType(o.numbering));
    return prJsCallReturn(call, prJsObjectValue(result));
}

constexpr PrJsMember kRelativeTimeFormatMembers[] = {
    intlMethod("format", 2, relativeTimeFormatFormat<false>),
    intlMethod("formatToParts", 2, relativeTimeFormatFormat<true>),
    intlMethod("resolvedOptions", 0, relativeTimeFormatResolvedOptions),
};

} // namespace

void intlBindLists(PrJsRealm* realm, IntlRealm* data, PrJsObject* intl) {
    intlDefineClass(realm, data, intl, prJsRealmObjectPrototype(realm), {
        .id = IntlClass_ListFormat,
        .name = "ListFormat",
        .hostClass = &kListFormatClass,
        .members = kListFormatMembers,
        .memberCount = countOf(kListFormatMembers),
        .construct = listFormatConstruct,
        .length = 0,
    });
}

void intlBindRelativeTimes(PrJsRealm* realm, IntlRealm* data, PrJsObject* intl) {
    intlDefineClass(realm, data, intl, prJsRealmObjectPrototype(realm), {
        .id = IntlClass_RelativeTimeFormat,
        .name = "RelativeTimeFormat",
        .hostClass = &kRelativeTimeFormatClass,
        .members = kRelativeTimeFormatMembers,
        .memberCount = countOf(kRelativeTimeFormatMembers),
        .construct = relativeTimeFormatConstruct,
        .length = 0,
    });
}

} // namespace pr_impl
