// JavaScript binding of ECMA-402's Intl.DisplayNames, over lib/intl's display names (pr/intl_display_names.h).
//
// ECMA-402 - https://tc39.es/ecma402/#intl-displaynames-objects

#include "intl/js/src/intl_js_display.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/count_of.h"
#include "pr/intl_display_names.h"
#include "pr/locale_id.h"
#include "pr/memory.h"
#include "pr/raw_string.h"
#include "pr/text_buffer.h"

namespace pr_impl {

namespace {

constexpr const char* kStyles[] = {"long", "short", "narrow"};
constexpr const char* kTypes[] = {"language", "region", "script", "currency", "calendar", "dateTimeField"};
constexpr const char* kFallbacks[] = {"code", "none"};
constexpr const char* kLanguageDisplays[] = {"dialect", "standard"};

// A DisplayNames: its locale's tag, its names, and whether a code that it has no name of is undefined.
struct DisplayNames {
    PrRawString tag;
    PrIntlDisplayNames* PR_NULLABLE names;
    bool fallbackNone;
};

constexpr PrJsHostClass kDisplayNamesClass = {
    .name = "Intl.DisplayNames",
    .releaseFn = [](void* handle) {
        DisplayNames* names = static_cast<DisplayNames*>(handle);
        prRawStringReset(&names->tag);
        prIntlDisplayNamesDestroy(names->names);
        prMemoryFree(names);
    },
};

DisplayNames* PR_NULLABLE displayNamesThis(PrJsCall* call, PrStringView method) {
    return static_cast<DisplayNames*>(intlThis(call, &kDisplayNamesClass, method));
}

// Intl.DisplayNames (ECMA-402 #sec-Intl.DisplayNames): the options, in their order, and a locale with no keys.
bool displayNamesConstruct(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return intlThrow(realm, PrJsErrorKind_TypeError, "Intl.DisplayNames is called without new");
    PrJsObject* prototype = nullptr;
    if (!intlPrototypeFrom(call, IntlClass_DisplayNames, &prototype))
        return false;
    IntlLocaleList list = {};
    PrJsValue options = prJsUndefined();
    uint32_t matcher = 1;
    uint32_t style = 0;
    uint32_t fallback = 0;
    uint32_t languageDisplay = 0;
    PrStringView typeText = {};
    bool hasType = false;
    uint32_t type = 0;
    bool ok = intlCanonicalizeLocaleList(realm, prJsCallArg(call, 0), &list) &&
        intlOptionsObject(realm, prJsCallArg(call, 1), &options) &&
        intlEnumOption(realm, options, "localeMatcher", kIntlLocaleMatchers, 1, &matcher) &&
        intlEnumOption(realm, options, "style", kStyles, 0, &style) &&
        intlStringOption(realm, options, "type", kTypes, &typeText, &hasType, &type);
    if (ok && !hasType)
        ok = intlThrow(realm, PrJsErrorKind_TypeError, "type is required");
    ok = ok && intlEnumOption(realm, options, "fallback", kFallbacks, 0, &fallback) &&
        intlEnumOption(realm, options, "languageDisplay", kLanguageDisplays, 0, &languageDisplay);
    if (ok) {
        PrIntlLocale locale =
            prIntlLocaleLookup(list.views.data, list.views.count, intlDefaultLocale(prJsRealmHeap(realm))).locale;
        PrIntlDisplayNamesOptions o = {
            .type = PrIntlDisplayType(type),
            .style = PrIntlDisplayStyle(style),
            .languageDisplay = PrIntlLanguageDisplay(languageDisplay),
        };
        DisplayNames* names = alloc<DisplayNames>();
        *names = {
            .tag = prRawStringCopy(prIntlLocaleTag(locale)),
            .names = prIntlDisplayNamesCreate(locale, &o),
            .fallbackNone = fallback == 1,
        };
        prJsCallReturn(call, prJsObjectValue(intlWrap(realm, IntlClass_DisplayNames, &kDisplayNamesClass, names,
            prototype)));
    }
    intlLocaleListReset(&list);
    return ok;
}

// Returns whether `code` is a calendar's type: segments of 3 to 8 letters and digits, joined by hyphens.
bool isCalendarType(PrStringView code) {
    size_t length = 0;
    for (size_t i = 0; i <= code.size; ++i) {
        if (i == code.size || code.data[i] == '-') {
            if (length < 3 || length > 8)
                return false;
            length = 0;
        } else if (prAsciiIsLetter(code.data[i]) || prAsciiIsDigit(code.data[i])) {
            ++length;
        } else {
            return false;
        }
    }
    return true;
}

// Writes the canonical form of `code` for the type (ECMA-402 #sec-canonicalcodefordisplaynames) to `out`. Returns false
// with a RangeError pending for a code that is not well-formed.
bool canonicalCode(PrJsRealm* realm, PrIntlDisplayType type, PrStringView code, PrTextBuffer* out) {
    bool ok = false;
    switch (type) {
        case PrIntlDisplayType_Language: {
            // A language identifier with no extensions, which root is not.
            ok = prLocaleIdCanonicalize(code, out) && !prAsciiEqualsFold(code, "root");
            ok = ok && prLocaleIdParts(prTextBufferView(out)).base.size == out->size;
            break;
        }
        case PrIntlDisplayType_Region:
            ok = prLocaleIdIsRegionSubtag(code);
            for (size_t i = 0; ok && i < code.size; ++i)
                prTextBufferAppendChar(out, prAsciiUpper(code.data[i]));
            break;
        case PrIntlDisplayType_Script:
            ok = prLocaleIdIsScriptSubtag(code);
            for (size_t i = 0; ok && i < code.size; ++i)
                prTextBufferAppendChar(out, i == 0 ? prAsciiUpper(code.data[i]) : prAsciiLower(code.data[i]));
            break;
        case PrIntlDisplayType_Currency:
            ok = code.size == 3 && prAsciiIsLetter(code.data[0]) && prAsciiIsLetter(code.data[1]) &&
                prAsciiIsLetter(code.data[2]);
            for (size_t i = 0; ok && i < code.size; ++i)
                prTextBufferAppendChar(out, prAsciiUpper(code.data[i]));
            break;
        case PrIntlDisplayType_Calendar:
            ok = isCalendarType(code);
            for (size_t i = 0; ok && i < code.size; ++i)
                prTextBufferAppendChar(out, prAsciiLower(code.data[i]));
            break;
        default:
            ok = prIntlDateTimeFieldFromCode(code) != PrIntlDateTimeField_Count;
            if (ok)
                prTextBufferAppend(out, code);
            break;
    }
    return ok || intlInvalidOption(realm, "code", code);
}

// Intl.DisplayNames.prototype.of (ECMA-402 #sec-Intl.DisplayNames.prototype.of).
bool displayNamesOf(void* PR_NULLABLE, PrJsCall* call) {
    DisplayNames* names = displayNamesThis(call, "Intl.DisplayNames.prototype.of");
    PrJsRealm* realm = prJsCallRealm(call);
    PrStringView code = {};
    if (names == nullptr || !prJsValueToString(realm, prJsCallArg(call, 0), &code))
        return false;
    PrTextBuffer canonical = {};
    bool ok = canonicalCode(realm, prIntlDisplayNamesOptions(names->names)->type, code, &canonical);
    if (ok) {
        PrTextBuffer name = {};
        bool found = prIntlDisplayNamesAppend(names->names, prTextBufferView(&canonical), &name);
        if (!found && names->fallbackNone)
            prJsCallReturn(call, prJsUndefined());
        else
            intlReturnText(call, prTextBufferView(&name));
        prTextBufferReset(&name);
    }
    prTextBufferReset(&canonical);
    return ok;
}

bool displayNamesResolvedOptions(void* PR_NULLABLE, PrJsCall* call) {
    DisplayNames* names = displayNamesThis(call, "Intl.DisplayNames.prototype.resolvedOptions");
    if (names == nullptr)
        return false;
    PrJsRealm* realm = prJsCallRealm(call);
    const PrIntlDisplayNamesOptions& o = *prIntlDisplayNamesOptions(names->names);
    PrJsObject* result = intlObject(realm);
    intlDefineString(realm, result, "locale", prRawStringView(&names->tag));
    intlDefineString(realm, result, "style", kStyles[o.style]);
    intlDefineString(realm, result, "type", kTypes[o.type]);
    intlDefineString(realm, result, "fallback", kFallbacks[names->fallbackNone ? 1 : 0]);
    if (o.type == PrIntlDisplayType_Language)
        intlDefineString(realm, result, "languageDisplay", kLanguageDisplays[o.languageDisplay]);
    return prJsCallReturn(call, prJsObjectValue(result));
}

constexpr PrJsMember kDisplayNamesMembers[] = {
    intlMethod("of", 1, displayNamesOf),
    intlMethod("resolvedOptions", 0, displayNamesResolvedOptions),
};

} // namespace

void intlBindDisplayNames(PrJsRealm* realm, IntlRealm* data, PrJsObject* intl) {
    intlDefineClass(realm, data, intl, prJsRealmObjectPrototype(realm), {
        .id = IntlClass_DisplayNames,
        .name = "DisplayNames",
        .hostClass = &kDisplayNamesClass,
        .members = kDisplayNamesMembers,
        .memberCount = countOf(kDisplayNamesMembers),
        .construct = displayNamesConstruct,
        .length = 2,
    });
}

} // namespace pr_impl
