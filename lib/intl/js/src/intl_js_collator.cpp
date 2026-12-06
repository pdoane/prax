// JavaScript binding of ECMA-402's Intl.Collator and String.prototype.localeCompare, over lib/intl's collators
// (pr/intl_collator.h), and of String.prototype.toLocaleLowerCase and toLocaleUpperCase, over lib/unicode's case
// mappings (pr/unicode.h).
//
// ECMA-402 - https://tc39.es/ecma402/#collator-objects

#include "intl/js/src/intl_js_collator.h"

#include "pr/alloc.h"
#include "pr/count_of.h"
#include "pr/intl_collation.h"
#include "pr/intl_collator.h"
#include "pr/locale_id.h"
#include "pr/memory.h"
#include "pr/raw_string.h"
#include "pr/text_buffer.h"
#include "pr/unicode.h"

namespace pr_impl {

namespace {

constexpr const char* kUsages[] = {"sort", "search"};
constexpr const char* kSensitivities[] = {"base", "accent", "case", "variant"};
constexpr const char* kCaseFirsts[] = {"upper", "lower", "false"};

// A Collator's usage and sensitivity, the indices of their options' values.
enum {
    Usage_Sort,
    Usage_Search,
};
typedef uint8_t Usage;

enum {
    Sensitivity_Base,
    Sensitivity_Accent,
    Sensitivity_Case,
    Sensitivity_Variant,
};
typedef uint8_t Sensitivity;

// A Collator: its locale's tag, its usage and sensitivity, the collation that it resolved to, None for the locale's
// default, and its collator.
struct Collator {
    PrRawString tag;
    Usage usage;
    Sensitivity sensitivity;
    PrCollation collation;
    PrIntlCollator* PR_NULLABLE collator;
};

void collatorReset(Collator* collator) {
    prRawStringReset(&collator->tag);
    prIntlCollatorDestroy(collator->collator);
    collator->collator = nullptr;
}

constexpr PrJsHostClass kCollatorClass = {
    .name = "Intl.Collator",
    .releaseFn = [](void* handle) {
        collatorReset(static_cast<Collator*>(handle));
        prMemoryFree(handle);
    },
};

Collator* PR_NULLABLE collatorThis(PrJsCall* call, PrStringView method) {
    return static_cast<Collator*>(intlThis(call, &kCollatorClass, method));
}

// Returns the case first of a kf value, or None for any other.
PrCaseFirst caseFirstOf(PrStringView value) {
    for (uint32_t i = 0; i < countOf(kCaseFirsts); ++i) {
        if (value == kCaseFirsts[i])
            return PrCaseFirst(PrCaseFirst_Upper + i);
    }
    return PrCaseFirst_None;
}

// Returns whether a kn value is one, and writes its numeric: the empty value stands for true.
bool numericOf(PrStringView value, PrCollationNumeric* out) {
    if (value.isEmpty() || value == "true")
        *out = PrCollationNumeric_On;
    else if (value == "false")
        *out = PrCollationNumeric_Off;
    else
        return false;
    return true;
}

// Initializes a Collator from its arguments (ECMA-402 #sec-initializecollator).
bool collatorInit(PrJsRealm* realm, PrJsValue locales, PrJsValue optionsValue, Collator* out) {
    IntlLocaleList list = {};
    PrJsValue options = prJsUndefined();
    uint32_t usage = Usage_Sort;
    uint32_t matcher = 1;
    PrStringView collationOption = {};
    bool hasCollation = false;
    bool numericOption = false;
    bool hasNumeric = false;
    PrStringView caseFirstOption = {};
    bool hasCaseFirst = false;
    uint32_t caseFirstIndex = 0;
    bool ok = intlCanonicalizeLocaleList(realm, locales, &list) && intlCoerceOptions(realm, optionsValue, &options) &&
        intlEnumOption(realm, options, "usage", kUsages, Usage_Sort, &usage) &&
        intlEnumOption(realm, options, "localeMatcher", kIntlLocaleMatchers, 1, &matcher) &&
        intlStringOption(realm, options, "collation", {}, &collationOption, &hasCollation);
    if (ok && hasCollation && !prLocaleIdIsKeywordValue(collationOption))
        ok = intlInvalidOption(realm, "collation", collationOption);
    ok = ok && intlBooleanOption(realm, options, "numeric", &numericOption, &hasNumeric) &&
        intlStringOption(realm, options, "caseFirst", kCaseFirsts, &caseFirstOption, &hasCaseFirst, &caseFirstIndex);

    // ResolveLocale with the keys co, kf and kn (ECMA-402 #sec-resolvelocale). Each key takes the keyword's value where
    // the locale has it, and the option's where it gives another value that the locale has; the tag keeps a keyword
    // whose value is the one taken. A search's collation is the locale's search collation, which no other replaces.
    PrIntlLocaleMatch match = {};
    PrStringView requested = {};
    if (ok) {
        match = prIntlLocaleLookup(list.views.data, list.views.count, intlDefaultLocale(prJsRealmHeap(realm)));
        if (match.requested != kPrIntlRequestedNone)
            requested = list.views.data[match.requested];
    }
    PrCollation available[PrCollation_Count] = {};
    uint32_t availableCount = 0;
    if (ok && usage == Usage_Sort)
        availableCount = prIntlLocaleCollations(match.locale, available, PrCollation_Count);
    auto hasCollationType = [&](PrCollation c) {
        for (uint32_t i = 0; i < availableCount; ++i) {
            if (available[i] == c)
                return true;
        }
        return false;
    };
    PrStringView value = {};
    PrCollation collation = PrCollation_None;
    PrStringView collationKeyword = {};
    if (ok && prLocaleIdKeyword(requested, "co", &value) && hasCollationType(prCollationFromType(value))) {
        collation = prCollationFromType(value);
        collationKeyword = value;
    }
    if (hasCollation && hasCollationType(prCollationFromType(collationOption)) &&
            prCollationFromType(collationOption) != collation) {
        collation = prCollationFromType(collationOption);
        collationKeyword = {};
    }
    PrCaseFirst caseFirst = PrCaseFirst_None;
    PrStringView caseFirstKeyword = {};
    if (ok && prLocaleIdKeyword(requested, "kf", &value) && caseFirstOf(value) != PrCaseFirst_None) {
        caseFirst = caseFirstOf(value);
        caseFirstKeyword = value;
    }
    if (hasCaseFirst && PrCaseFirst(PrCaseFirst_Upper + caseFirstIndex) != caseFirst) {
        caseFirst = PrCaseFirst(PrCaseFirst_Upper + caseFirstIndex);
        caseFirstKeyword = {};
    }
    PrCollationNumeric numeric = PrCollationNumeric_None;
    bool numericKeyword = false;
    PrStringView numericValue = {};
    if (ok && prLocaleIdKeyword(requested, "kn", &numericValue) && numericOf(numericValue, &numeric))
        numericKeyword = true;
    PrCollationNumeric numericGiven = numericOption ? PrCollationNumeric_On : PrCollationNumeric_Off;
    if (hasNumeric && numericGiven != numeric) {
        numeric = numericGiven;
        numericKeyword = false;
    }

    // The sensitivity and the punctuation, which the locale's collation decides where the options do not.
    uint32_t sensitivity = Sensitivity_Variant;
    bool ignorePunctuation = false;
    bool hasIgnorePunctuation = false;
    ok = ok && intlEnumOption(realm, options, "sensitivity", kSensitivities, Sensitivity_Variant, &sensitivity) &&
        intlBooleanOption(realm, options, "ignorePunctuation", &ignorePunctuation, &hasIgnorePunctuation);
    if (ok) {
        PrLocaleIdChange keywords[3];
        uint32_t keywordCount = 0;
        if (!collationKeyword.isNull())
            keywords[keywordCount++] = {"co", collationKeyword};
        if (!caseFirstKeyword.isNull())
            keywords[keywordCount++] = {"kf", caseFirstKeyword};
        if (numericKeyword)
            keywords[keywordCount++] = {"kn", numericValue.isEmpty() ? PrStringView("true") : numericValue};
        PrTextBuffer tag = {};
        PrLocaleIdChanges changes = {};
        changes.keywords = keywords;
        changes.keywordCount = keywordCount;
        prLocaleIdChange(prIntlLocaleTag(match.locale), &changes, &tag);
        out->tag = prTextBufferTake(&tag);
        out->usage = Usage(usage);
        out->sensitivity = Sensitivity(sensitivity);
        out->collation = collation;
        PrIntlCollatorOptions o = prIntlCollatorOptionsDefault();
        o.collation = usage == Usage_Search ? PrCollation_Search : collation;
        // Base letters, accents, case, or every difference (ECMA-402 #sec-collator-comparestrings).
        constexpr PrIntlCollationStrength kStrengths[] = {
            PrIntlCollationStrength_Primary,
            PrIntlCollationStrength_Secondary,
            PrIntlCollationStrength_Primary,
            PrIntlCollationStrength_Tertiary,
        };
        o.strength = kStrengths[sensitivity];
        o.caseLevel = sensitivity == Sensitivity_Case;
        if (hasIgnorePunctuation)
            o.alternate = ignorePunctuation ? PrIntlCollationAlternate_Shifted : PrIntlCollationAlternate_NonIgnorable;
        o.caseFirst = caseFirst;
        o.numeric = numeric;
        out->collator = prIntlCollatorCreate(match.locale, &o);
    }
    intlLocaleListReset(&list);
    return ok;
}

// Intl.Collator (ECMA-402 #sec-intl.collator): an object of the new target's prototype, or of the realm's where it is
// called as a function, which is read before the options.
bool collatorConstruct(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsObject* prototype = nullptr;
    if (!intlPrototypeFrom(call, IntlClass_Collator, &prototype))
        return false;
    Collator* collator = allocZeroed<Collator>();
    if (!collatorInit(realm, prJsCallArg(call, 0), prJsCallArg(call, 1), collator)) {
        kCollatorClass.releaseFn(collator);
        return false;
    }
    return prJsCallReturn(call, prJsObjectValue(intlWrap(realm, IntlClass_Collator, &kCollatorClass, collator,
        prototype)));
}

// Sets the call's result to the comparison of `x` and `y`, each converted to a string, by `collator` (ECMA-402
// #sec-collator-comparestrings).
bool compareValues(PrJsCall* call, PrIntlCollator* collator, PrJsValue x, PrJsValue y) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrStringView a = {};
    PrStringView b = {};
    return prJsValueToString(realm, x, &a) && prJsValueToString(realm, y, &b) &&
        prJsCallReturn(call, prJsNumber(prIntlCollatorCompare(collator, a, b)));
}

// The function that compare returns, bound to its Collator.
bool collatorBound(void* PR_NULLABLE, PrJsCall* call) {
    Collator* collator = static_cast<Collator*>(prJsValueHandle(prJsCallHeld(call), &kCollatorClass));
    return compareValues(call, collator->collator, prJsCallArg(call, 0), prJsCallArg(call, 1));
}

bool collatorCompare(void* PR_NULLABLE, PrJsCall* call) {
    return collatorThis(call, "get Intl.Collator.prototype.compare") != nullptr &&
        prJsCallReturn(call, intlBoundFunction(call, prJsCallThis(call), 2, collatorBound));
}

bool collatorResolvedOptions(void* PR_NULLABLE, PrJsCall* call) {
    Collator* collator = collatorThis(call, "Intl.Collator.prototype.resolvedOptions");
    if (collator == nullptr)
        return false;
    PrJsRealm* realm = prJsCallRealm(call);
    const PrIntlCollatorOptions& o = *prIntlCollatorOptions(collator->collator);
    PrStringView collation = collator->collation != PrCollation_None ? prCollationType(collator->collation) : "default";
    PrJsObject* result = intlObject(realm);
    intlDefineString(realm, result, "locale", prRawStringView(&collator->tag));
    intlDefineString(realm, result, "usage", kUsages[collator->usage]);
    intlDefineString(realm, result, "sensitivity", kSensitivities[collator->sensitivity]);
    intlDefine(realm, result, "ignorePunctuation", prJsBool(o.alternate == PrIntlCollationAlternate_Shifted));
    intlDefineString(realm, result, "collation", collation);
    intlDefine(realm, result, "numeric", prJsBool(o.numeric == PrCollationNumeric_On));
    intlDefineString(realm, result, "caseFirst", kCaseFirsts[o.caseFirst - PrCaseFirst_Upper]);
    return prJsCallReturn(call, prJsObjectValue(result));
}

constexpr PrJsMember kCollatorMembers[] = {
    intlGetter("compare", collatorCompare),
    intlMethod("resolvedOptions", 0, collatorResolvedOptions),
};

// ---------------------------------------------------------------------------------------------------------------------
// String.prototype.localeCompare (ECMA-402 #sup-String.prototype.localeCompare)

// This string and `that`, compared by a Collator of the locales and options. The Collator of a heap's last call of
// localeCompare whose locales were undefined or a string and whose options were undefined, which no call observes being
// made: the locales, the empty view for undefined, the default locale then, and the Collator.
struct LocaleCompareCache {
    PrRawString locales;
    bool hasLocales;
    PrIntlLocale defaultLocale;
    Collator collator;
};

constexpr char kCacheKey = 0;

LocaleCompareCache* cacheOf(PrJsHeap* heap) {
    LocaleCompareCache* cache = static_cast<LocaleCompareCache*>(prJsHeapData(heap, &kCacheKey));
    if (cache == nullptr) {
        cache = allocZeroed<LocaleCompareCache>();
        prJsHeapSetData(heap, &kCacheKey, cache, [](void* data) {
            LocaleCompareCache* held = static_cast<LocaleCompareCache*>(data);
            prRawStringReset(&held->locales);
            collatorReset(&held->collator);
            prMemoryFree(held);
        }, nullptr);
    }
    return cache;
}

// Returns the cached Collator of `locales`, which is undefined or a string, making it if the cache holds another.
// Returns null, with an exception pending, if the locales are not well-formed.
PrIntlCollator* PR_NULLABLE cachedCollator(PrJsRealm* realm, PrJsValue locales) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    LocaleCompareCache* cache = cacheOf(heap);
    PrStringView key = {};
    bool hasLocales = !prJsValueIsUndefined(locales);
    if (hasLocales)
        key = prJsStringView(locales);
    PrIntlLocale defaultLocale = intlDefaultLocale(heap);
    if (cache->collator.collator != nullptr && cache->hasLocales == hasLocales &&
            prRawStringView(&cache->locales) == key && cache->defaultLocale == defaultLocale)
        return cache->collator.collator;
    Collator made = {};
    if (!collatorInit(realm, locales, prJsUndefined(), &made)) {
        collatorReset(&made);
        return nullptr;
    }
    collatorReset(&cache->collator);
    prRawStringReset(&cache->locales);
    *cache = {
        .locales = prRawStringCopy(key),
        .hasLocales = hasLocales,
        .defaultLocale = defaultLocale,
        .collator = made,
    };
    return cache->collator.collator;
}

// The string of a String method's receiver: RequireObjectCoercible (ecma262/#sec-requireobjectcoercible), and then
// ToString.
bool thisString(PrJsCall* call, PrStringView method, PrStringView* out) {
    PrJsValue receiver = prJsCallThis(call);
    PrJsRealm* realm = prJsCallRealm(call);
    if (prJsValueIsUndefined(receiver) || prJsValueIsNull(receiver))
        return intlThrow(realm, PrJsErrorKind_TypeError, "String.prototype.", method, " called on null or undefined");
    return prJsValueToString(realm, receiver, out);
}

bool localeCompare(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrStringView text = {};
    PrStringView that = {};
    if (!thisString(call, "localeCompare", &text) || !prJsValueToString(realm, prJsCallArg(call, 0), &that))
        return false;
    PrJsValue locales = prJsCallArg(call, 1);
    PrJsValue options = prJsCallArg(call, 2);
    if (prJsValueIsUndefined(options) && (prJsValueIsUndefined(locales) || prJsValueIsString(locales))) {
        PrIntlCollator* collator = cachedCollator(realm, locales);
        return collator != nullptr && prJsCallReturn(call, prJsNumber(prIntlCollatorCompare(collator, text, that)));
    }
    Collator collator = {};
    bool ok = collatorInit(realm, locales, options, &collator) &&
        prJsCallReturn(call, prJsNumber(prIntlCollatorCompare(collator.collator, text, that)));
    collatorReset(&collator);
    return ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// String.prototype.toLocaleLowerCase and toLocaleUpperCase (ECMA-402 #sup-string.prototype.tolocalelowercase)

// This string in the case mapping of the first of the locales, or of the default locale (ECMA-402 #sec-transform-case),
// by the context, a PrUnicodeCase. The mapping is the language's: the language of a locale whose mapping lib/unicode
// tailors, and any other's the default.
bool transformCase(void* PR_NULLABLE context, PrJsCall* call) {
    PrUnicodeCase target = PrUnicodeCase(uintptr_t(context));
    PrJsRealm* realm = prJsCallRealm(call);
    PrStringView text = {};
    if (!thisString(call, target == PrUnicodeCase_Upper ? "toLocaleUpperCase" : "toLocaleLowerCase", &text))
        return false;
    IntlLocaleList list = {};
    bool ok = intlCanonicalizeLocaleList(realm, prJsCallArg(call, 0), &list);
    if (ok) {
        PrStringView tag =
            list.views.count != 0 ? list.views.data[0] : prIntlLocaleTag(intlDefaultLocale(prJsRealmHeap(realm)));
        PrTextBuffer out = {};
        prUnicodeAppendCase(text, target, prLocaleLanguage(prLocaleFromId(tag)), &out);
        intlReturnText(call, prTextBufferView(&out));
        prTextBufferReset(&out);
    }
    intlLocaleListReset(&list);
    return ok;
}

} // namespace

void intlBindCollators(PrJsRealm* realm, IntlRealm* data, PrJsObject* intl) {
    intlDefineClass(realm, data, intl, prJsRealmObjectPrototype(realm), {
        .id = IntlClass_Collator,
        .name = "Collator",
        .hostClass = &kCollatorClass,
        .members = kCollatorMembers,
        .memberCount = countOf(kCollatorMembers),
        .construct = collatorConstruct,
        .length = 0,
    });
    intlReplaceMethod(realm, "String", "localeCompare", 1, localeCompare, nullptr, prJsUndefined());
}

void intlBindCases(PrJsRealm* realm) {
    intlReplaceMethod(realm, "String", "toLocaleLowerCase", 0, transformCase,
        reinterpret_cast<void*>(uintptr_t(PrUnicodeCase_Lower)), prJsUndefined());
    intlReplaceMethod(realm, "String", "toLocaleUpperCase", 0, transformCase,
        reinterpret_cast<void*>(uintptr_t(PrUnicodeCase_Upper)), prJsUndefined());
}

} // namespace pr_impl
