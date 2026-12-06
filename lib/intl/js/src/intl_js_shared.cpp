// What the Intl binding's services share.
//
// ECMA-402 - https://tc39.es/ecma402/

#include "intl/js/src/intl_js_shared.h"

#include "pr/alloc.h"
#include "pr/float.h"
#include "pr/intl_number.h"
#include "pr/locale_id.h"
#include "pr/memory.h"

namespace pr_impl {

namespace {

// What the binding keeps for a heap: the user's languages, and the default locale that they give.
struct IntlHeap {
    PrRawString languages;
    PrIntlLocale defaultLocale;
};

constexpr char kHeapKey = 0;
constexpr char kRealmKey = 0;

IntlHeap* heapOf(PrJsHeap* heap) {
    IntlHeap* data = static_cast<IntlHeap*>(prJsHeapData(heap, &kHeapKey));
    if (data == nullptr) {
        data = allocZeroed<IntlHeap>();
        data->defaultLocale = prIntlDefaultLocale({});
        prJsHeapSetData(heap, &kHeapKey, data, [](void* held) {
            prRawStringReset(&static_cast<IntlHeap*>(held)->languages);
            prMemoryFree(held);
        }, nullptr);
    }
    return data;
}

// Adds `tag` to the list unless it has it, and takes it either way.
void add(IntlLocaleList* list, PrRawString tag) {
    for (const PrRawString& other : list->tags.span()) {
        if (prRawStringView(&other) == prRawStringView(&tag)) {
            prRawStringReset(&tag);
            return;
        }
    }
    list->tags.push(tag);
}

// Reads the canonical identifier of a locale's value: an Intl.Locale's own, or a string's canonical form. Returns
// false, with a TypeError pending for a value that is neither a string nor an object and a RangeError for a string that
// is not well-formed.
bool canonicalTag(PrJsRealm* realm, PrJsValue value, PrRawString* out) {
    if (IntlLocaleObject* locale = static_cast<IntlLocaleObject*>(prJsValueHandle(value, &kIntlLocaleClass))) {
        *out = prRawStringClone(&locale->tag);
        return true;
    }
    if (!prJsValueIsString(value) && prJsValueObject(value) == nullptr)
        return intlThrow(realm, PrJsErrorKind_TypeError, "A locale is a string or an object");
    PrStringView text = {};
    if (!prJsValueToString(realm, value, &text))
        return false;
    PrTextBuffer canonical = {};
    if (!prLocaleIdCanonicalize(text, &canonical)) {
        prTextBufferReset(&canonical);
        return intlThrow(realm, PrJsErrorKind_RangeError, "Incorrect locale information provided: ", text);
    }
    *out = prTextBufferTake(&canonical);
    return true;
}

// LengthOfArrayLike (ecma262/#sec-lengthofarraylike): ToLength of the object's length.
bool lengthOf(PrJsRealm* realm, PrJsValue object, double* out) {
    PrJsValue length = prJsUndefined();
    double number = 0;
    if (!prJsValueProperty(realm, object, "length", &length) || !prJsValueToNumber(realm, length, &number))
        return false;
    number = prF64IsNan(number) ? 0 : prF64Trunc(number);
    constexpr double kMaxLength = 9007199254740991.0;
    *out = number < 0 ? 0 : number > kMaxLength ? kMaxLength : number;
    return true;
}

// Writes the decimal digits of `k`, an integer index, to `buffer`, and returns them.
PrStringView indexName(double k, char (&buffer)[24]) {
    uint64_t value = uint64_t(k);
    size_t at = sizeof(buffer);
    do {
        buffer[--at] = char('0' + value % 10);
        value /= 10;
    } while (value != 0);
    return {buffer + at, sizeof(buffer) - at};
}

} // namespace

constexpr PrJsHostClass kIntlLocaleClass = {
    .name = "Intl.Locale",
    .releaseFn = [](void* handle) {
        prRawStringReset(&static_cast<IntlLocaleObject*>(handle)->tag);
        prMemoryFree(handle);
    },
};

// ---------------------------------------------------------------------------------------------------------------------
// Services

IntlRealm* PR_NULLABLE intlRealm(const PrJsRealm* realm) {
    return static_cast<IntlRealm*>(prJsRealmData(realm, &kRealmKey));
}

IntlRealm* intlRealmCreate(PrJsRealm* realm) {
    IntlRealm* data = allocZeroed<IntlRealm>();
    data->fallbackSymbol = prJsSymbolCreate(prJsRealmHeap(realm), "IntlLegacyConstructedSymbol");
    auto trace = [](void* held, PrJsTracer* tracer) {
        IntlRealm* each = static_cast<IntlRealm*>(held);
        for (uint32_t i = 0; i < IntlClass_Count; ++i) {
            prJsTracerVisit(tracer, each->constructors[i]);
            prJsTracerVisit(tracer, each->prototypes[i]);
        }
        prJsTracerVisit(tracer, each->fallbackSymbol);
    };
    prJsRealmSetData(realm, &kRealmKey, data, [](void* held) { prMemoryFree(held); }, trace);
    return data;
}

void intlDefineClass(PrJsRealm* realm, IntlRealm* data, PrJsObject* intl, PrJsObject* parent, const IntlClassDesc& desc) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    PrJsObject* prototype = prJsObjectCreateInheriting(heap, parent);
    prJsObjectDefineMembers(realm, prototype, desc.members, desc.memberCount, nullptr);
    data->prototypes[desc.id] = prJsObjectValue(prototype);
    prJsRealmSetPrototype(realm, desc.hostClass, prototype);
    if (desc.construct == nullptr)
        return;
    PrTextBuffer tag = {};
    prTextBufferAppend(&tag, "Intl.");
    prTextBufferAppend(&tag, desc.name);
    prJsObjectDefineSymbol(heap, prototype, PrJsWellKnownSymbol_ToStringTag, prJsString(heap, prTextBufferView(&tag)),
        PrJsAttribute_Configurable);
    prTextBufferReset(&tag);
    PrJsObject* constructor = prJsObjectCreateConstructor(realm, desc.name, desc.length, desc.construct, nullptr,
        prototype);
    if (desc.id != IntlClass_Locale) {
        static constexpr PrJsMember kStatics[] = {intlMethod("supportedLocalesOf", 1, intlSupportedLocalesOf)};
        prJsObjectDefineMembers(realm, constructor, kStatics, 1, nullptr);
    }
    data->constructors[desc.id] = prJsObjectValue(constructor);
    prJsObjectDefine(heap, intl, desc.name, prJsObjectValue(constructor), PrJsAttribute_Hidden);
}

bool intlPrototypeFrom(PrJsCall* call, IntlClass id, PrJsObject** out) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsValue newTarget = prJsCallNewTarget(call);
    PrJsObject* target = prJsValueObject(newTarget);
    if (target != nullptr) {
        PrJsValue prototype = prJsUndefined();
        if (!prJsValueProperty(realm, newTarget, "prototype", &prototype))
            return false;
        if (PrJsObject* object = prJsValueObject(prototype)) {
            *out = object;
            return true;
        }
        PrJsRealm* home = realm;
        if (!prJsFunctionRealm(realm, target, &home))
            return false;
        if (intlRealm(home) != nullptr)
            realm = home;
    }
    *out = prJsValueObject(intlRealm(realm)->prototypes[id]);
    return true;
}

PrJsObject* intlWrap(PrJsRealm* realm, IntlClass id, const PrJsHostClass* hostClass, void* handle,
        PrJsObject* prototype) {
    PrJsObject* wrapper = prJsWrap(realm, hostClass, handle);
    if (prJsValueObject(intlRealm(realm)->prototypes[id]) != prototype)
        prJsObjectSetPrototype(prJsRealmHeap(realm), wrapper, prototype);
    return wrapper;
}

void* PR_NULLABLE intlThis(PrJsCall* call, const PrJsHostClass* hostClass, PrStringView method) {
    void* handle = prJsValueHandle(prJsCallThis(call), hostClass);
    if (handle == nullptr) {
        intlThrow(prJsCallRealm(call), PrJsErrorKind_TypeError, method, " called on an object that is not an ",
            hostClass->name);
    }
    return handle;
}

PrJsValue intlBoundFunction(PrJsCall* call, PrJsValue object, uint32_t length, PrJsNativeFn fn) {
    PrJsObject* wrapper = prJsValueObject(object);
    PrJsValue bound = prJsWrapperInternal(wrapper, 0);
    if (prJsValueIsUndefined(bound)) {
        bound = prJsObjectValue(prJsObjectCreateFunctionHolding(prJsCallRealm(call), "", length, fn, nullptr, object));
        prJsWrapperSetInternal(wrapper, 0, bound);
    }
    return bound;
}

bool intlChain(PrJsCall* call, IntlClass id, PrJsValue object) {
    PrJsRealm* realm = prJsCallRealm(call);
    IntlRealm* data = intlRealm(realm);
    PrJsValue receiver = prJsCallThis(call);
    bool instance = false;
    if (!prJsOrdinaryHasInstance(realm, data->constructors[id], receiver, &instance))
        return false;
    if (!instance)
        return prJsCallReturn(call, object);
    return prJsObjectDefinePropertyOrThrow(realm, prJsValueObject(receiver), data->fallbackSymbol, object, 0) &&
        prJsCallReturn(call, receiver);
}

bool intlUnwrap(PrJsRealm* realm, IntlClass id, const PrJsHostClass* hostClass, PrJsValue value, PrJsValue* out) {
    *out = value;
    if (prJsValueObject(value) == nullptr || prJsValueHandle(value, hostClass) != nullptr)
        return true;
    IntlRealm* data = intlRealm(realm);
    bool instance = false;
    if (!prJsOrdinaryHasInstance(realm, data->constructors[id], value, &instance))
        return false;
    return !instance || prJsValueKeyedProperty(realm, value, data->fallbackSymbol, out);
}

// ---------------------------------------------------------------------------------------------------------------------
// Locales

PrIntlLocale intlDefaultLocale(PrJsHeap* heap) {
    return heapOf(heap)->defaultLocale;
}

void intlSetLanguages(PrJsHeap* heap, PrStringView languages) {
    IntlHeap* data = heapOf(heap);
    prRawStringReset(&data->languages);
    data->languages = prRawStringCopy(languages);
    data->defaultLocale = prIntlDefaultLocale(languages);
}

bool intlCanonicalizeLocaleList(PrJsRealm* realm, PrJsValue locales, IntlLocaleList* out) {
    bool ok = true;
    PrRawString tag = {};
    if (prJsValueIsUndefined(locales)) {
        // No locales.
    } else if (prJsValueIsString(locales) || prJsValueHandle(locales, &kIntlLocaleClass) != nullptr) {
        ok = canonicalTag(realm, locales, &tag);
        if (ok)
            add(out, tag);
    } else {
        PrJsObject* object = nullptr;
        double length = 0;
        ok = prJsValueToObject(realm, locales, &object) && lengthOf(realm, prJsObjectValue(object), &length);
        for (double k = 0; ok && k < length; ++k) {
            char buffer[24];
            PrStringView name = indexName(k, buffer);
            bool present = false;
            ok = prJsObjectHasProperty(realm, object, name, &present);
            if (ok && present) {
                PrJsValue item = prJsUndefined();
                ok = prJsValueProperty(realm, prJsObjectValue(object), name, &item) && canonicalTag(realm, item, &tag);
                if (ok)
                    add(out, tag);
            }
        }
    }
    for (const PrRawString& each : out->tags.span())
        out->views.push(prRawStringView(&each));
    return ok;
}

void intlLocaleListReset(IntlLocaleList* list) {
    for (PrRawString& tag : list->tags.span())
        prRawStringReset(&tag);
    list->tags.reset();
    list->views.reset();
}

void intlResolveNumbering(PrJsHeap* heap, const IntlLocaleList& list, PrStringView option, PrIntlLocale* locale,
        PrNumberingSystem* numbering, PrRawString* tag) {
    PrIntlLocaleMatch match = prIntlLocaleLookup(list.views.data, list.views.count, intlDefaultLocale(heap));
    *locale = match.locale;
    PrNumberingSystem value = prIntlNumberingSystem(match.locale, PrNumberingSystem_None);
    bool fromKeyword = false;
    PrStringView requested = {};
    if (match.requested != kPrIntlRequestedNone &&
            prLocaleIdKeyword(list.views.data[match.requested], "nu", &requested) && requested.size > 0) {
        PrNumberingSystem system = prNumberingSystemFromType(requested);
        if (prIntlNumberingSystemIsNumeric(system)) {
            value = system;
            fromKeyword = true;
        }
    }
    if (option.data != nullptr) {
        PrNumberingSystem system = prNumberingSystemFromType(option);
        if (system != value && prIntlNumberingSystemIsNumeric(system)) {
            value = system;
            fromKeyword = false;
        }
    }
    *numbering = value;
    PrTextBuffer text = {};
    PrStringView available = prIntlLocaleTag(match.locale);
    if (fromKeyword) {
        PrLocaleIdChange keyword = {"nu", prNumberingSystemType(value)};
        PrLocaleIdChanges changes = {};
        changes.keywords = &keyword;
        changes.keywordCount = 1;
        prLocaleIdChange(available, &changes, &text);
    } else {
        prTextBufferAppend(&text, available);
    }
    *tag = prTextBufferTake(&text);
}

bool intlSupportedLocalesOf(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    IntlLocaleList list = {};
    PrJsValue options = prJsUndefined();
    uint32_t matcher = 1;
    bool ok = intlCanonicalizeLocaleList(realm, prJsCallArg(call, 0), &list) &&
        intlCoerceOptions(realm, prJsCallArg(call, 1), &options) &&
        intlEnumOption(realm, options, "localeMatcher", kIntlLocaleMatchers, 1, &matcher);
    if (ok) {
        RawArray<uint32_t> supported = {};
        supported.resize(list.views.count);
        uint32_t count = prIntlLocaleSupported(list.views.data, list.views.count, supported.data, supported.count);
        RawArray<PrStringView> tags = {};
        for (uint32_t i = 0; i < count; ++i)
            tags.push(list.views.data[supported.data[i]]);
        prJsCallReturn(call, intlStringArray(realm, tags.span()));
        tags.reset();
        supported.reset();
    }
    intlLocaleListReset(&list);
    return ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// Options

bool intlCoerceOptions(PrJsRealm* realm, PrJsValue value, PrJsValue* out) {
    *out = prJsUndefined();
    if (prJsValueIsUndefined(value))
        return true;
    PrJsObject* object = nullptr;
    if (!prJsValueToObject(realm, value, &object))
        return false;
    *out = prJsObjectValue(object);
    return true;
}

bool intlOptionsObject(PrJsRealm* realm, PrJsValue value, PrJsValue* out) {
    *out = prJsUndefined();
    if (prJsValueIsUndefined(value))
        return true;
    if (prJsValueObject(value) == nullptr)
        return intlThrow(realm, PrJsErrorKind_TypeError, "Options must be an object");
    *out = value;
    return true;
}

bool intlStringOption(PrJsRealm* realm, PrJsValue options, PrStringView name, Span<const char* const> values,
        PrStringView* out, bool* given, uint32_t* PR_NULLABLE index) {
    *given = false;
    if (prJsValueIsUndefined(options))
        return true;
    PrJsValue value = prJsUndefined();
    if (!prJsValueProperty(realm, options, name, &value))
        return false;
    if (prJsValueIsUndefined(value))
        return true;
    if (!prJsValueToString(realm, value, out))
        return false;
    *given = true;
    if (values.count() == 0)
        return true;
    for (uint32_t i = 0; i < values.count(); ++i) {
        if (*out == values[i]) {
            if (index != nullptr)
                *index = i;
            return true;
        }
    }
    return intlThrow(realm, PrJsErrorKind_RangeError, "Value ", *out, " out of range for option ", name);
}

bool intlEnumOption(PrJsRealm* realm, PrJsValue options, PrStringView name, Span<const char* const> values,
        uint32_t fallback, uint32_t* out) {
    PrStringView text = {};
    bool given = false;
    *out = fallback;
    return intlStringOption(realm, options, name, values, &text, &given, out);
}

bool intlBooleanOption(PrJsRealm* realm, PrJsValue options, PrStringView name, bool* out, bool* given) {
    *given = false;
    *out = false;
    if (prJsValueIsUndefined(options))
        return true;
    PrJsValue value = prJsUndefined();
    if (!prJsValueProperty(realm, options, name, &value))
        return false;
    *given = !prJsValueIsUndefined(value);
    *out = *given && prJsValueToBoolean(value);
    return true;
}

bool intlDefaultNumberOption(PrJsRealm* realm, PrJsValue value, PrStringView name, int32_t minimum, int32_t maximum,
        int32_t fallback, int32_t* out) {
    *out = fallback;
    if (prJsValueIsUndefined(value))
        return true;
    double number = 0;
    if (!prJsValueToNumber(realm, value, &number))
        return false;
    if (prF64IsNan(number) || number < minimum || number > maximum)
        return intlThrow(realm, PrJsErrorKind_RangeError, name, " value is out of range.");
    *out = int32_t(prF64Floor(number));
    return true;
}

bool intlNumberOption(PrJsRealm* realm, PrJsValue options, PrStringView name, int32_t minimum, int32_t maximum,
        int32_t fallback, int32_t* out) {
    *out = fallback;
    if (prJsValueIsUndefined(options))
        return true;
    PrJsValue value = prJsUndefined();
    return prJsValueProperty(realm, options, name, &value) &&
        intlDefaultNumberOption(realm, value, name, minimum, maximum, fallback, out);
}

bool intlInvalidOption(PrJsRealm* realm, PrStringView name, PrStringView value) {
    return intlThrow(realm, PrJsErrorKind_RangeError, "Invalid ", name, ": ", value);
}

// ---------------------------------------------------------------------------------------------------------------------
// Values

PrJsObject* intlObject(PrJsRealm* realm) {
    return prJsObjectCreateInheriting(prJsRealmHeap(realm), prJsRealmObjectPrototype(realm));
}

void intlDefine(PrJsRealm* realm, PrJsObject* object, PrStringView name, PrJsValue value) {
    prJsObjectDefine(prJsRealmHeap(realm), object, name, value, PrJsAttribute_All);
}

void intlDefineString(PrJsRealm* realm, PrJsObject* object, PrStringView name, PrStringView text) {
    intlDefine(realm, object, name, prJsString(prJsRealmHeap(realm), text));
}

PrJsValue intlStringArray(PrJsRealm* realm, Span<const PrStringView> strings) {
    PrJsObject* array = prJsObjectCreateArray(realm);
    for (PrStringView each : strings)
        prJsArrayPush(array, prJsString(prJsRealmHeap(realm), each));
    return prJsObjectValue(array);
}

PrJsValue intlPartsArray(PrJsRealm* realm, const PrIntlFormatted& formatted, bool sources) {
    PrJsObject* array = prJsObjectCreateArray(realm);
    for (uint32_t i = 0; i < formatted.partCount; ++i) {
        const PrIntlPart& part = formatted.parts[i];
        PrJsObject* object = intlObject(realm);
        intlDefineString(realm, object, "type", prIntlPartKindName(part.kind));
        intlDefineString(realm, object, "value", prIntlFormattedPart(&formatted, i));
        if (part.unit != PrIntlTimeUnit_None)
            intlDefineString(realm, object, "unit", prIntlTimeUnitName(part.unit));
        if (sources)
            intlDefineString(realm, object, "source", prIntlPartSourceName(part.source));
        prJsArrayPush(array, prJsObjectValue(object));
    }
    return prJsObjectValue(array);
}

bool intlReturnText(PrJsCall* call, PrStringView text) {
    return prJsCallReturn(call, prJsString(prJsRealmHeap(prJsCallRealm(call)), text));
}

bool intlReturnFormatted(PrJsCall* call, const PrIntlFormatted& formatted, bool toParts, bool sources) {
    if (toParts)
        return prJsCallReturn(call, intlPartsArray(prJsCallRealm(call), formatted, sources));
    return intlReturnText(call, prTextBufferView(&formatted.text));
}

PrJsObject* PR_NULLABLE intlBuiltinPrototype(PrJsRealm* realm, PrStringView constructor) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    PrJsObject* holder = prJsValueObject(prJsObjectOwnProperty(heap, prJsRealmGlobal(realm), constructor));
    if (holder == nullptr)
        return nullptr;
    return prJsValueObject(prJsObjectOwnProperty(heap, holder, "prototype"));
}

void intlReplaceMethod(PrJsRealm* realm, PrStringView constructor, PrStringView name, uint32_t length, PrJsNativeFn fn,
        void* PR_NULLABLE context, PrJsValue held) {
    PrJsObject* prototype = intlBuiltinPrototype(realm, constructor);
    if (prototype == nullptr)
        return;
    PrJsObject* method = prJsObjectCreateFunctionHolding(realm, name, length, fn, context, held);
    prJsObjectDefine(prJsRealmHeap(realm), prototype, name, prJsObjectValue(method), PrJsAttribute_Hidden);
}

} // namespace pr_impl
