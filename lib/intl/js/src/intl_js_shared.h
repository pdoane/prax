// What the Intl binding's services share: their classes and how a realm makes them, the user's languages that a heap
// keeps, locale lists and their resolution to available locales, and ECMA-402's reading of options.

#pragma once

#include "pr/base.h"
#include "pr/intl.h"
#include "pr/js.h"
#include "pr/locale_preferences.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/span.h"
#include "pr/string_ops.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// ---------------------------------------------------------------------------------------------------------------------
// Services

// The classes of the binding's objects, each of whose prototypes a realm keeps: Intl's constructors, and the objects
// that Segmenter makes, which have prototypes but no constructors.
enum {
    IntlClass_Locale,
    IntlClass_Collator,
    IntlClass_DateTimeFormat,
    IntlClass_DisplayNames,
    IntlClass_DurationFormat,
    IntlClass_ListFormat,
    IntlClass_NumberFormat,
    IntlClass_PluralRules,
    IntlClass_RelativeTimeFormat,
    IntlClass_Segmenter,
    IntlClass_Segments,
    IntlClass_SegmentIterator,
    IntlClass_Count,
};
typedef uint8_t IntlClass;

// What the binding keeps for a realm (prJsRealmSetData): its constructors and prototypes, which the steps of ECMA-402
// name as the realm's intrinsics, and %Intl%.[[FallbackSymbol]] (ECMA-402 #sec-intl-object).
struct IntlRealm {
    PrJsValue constructors[IntlClass_Count];
    PrJsValue prototypes[IntlClass_Count];
    PrJsValue fallbackSymbol;
};

// The realm's IntlRealm, or null for a realm that the binding has not bound.
IntlRealm* PR_NULLABLE intlRealm(const PrJsRealm* realm);

// Makes the realm's IntlRealm, with its fallback symbol, as the binding begins to bind the realm.
IntlRealm* intlRealmCreate(PrJsRealm* realm);

// A method of ECMA-402, an ECMAScript built-in: writable and configurable, not enumerable.
constexpr PrJsMember intlMethod(PrStringView name, uint32_t length, PrJsNativeFn function) {
    return {
        .kind = PrJsMemberKind_Method,
        .attributes = PrJsAttribute_Hidden,
        .name = name,
        .function = function,
        .length = length,
    };
}

// A getter of ECMA-402: configurable, not enumerable, without a setter.
constexpr PrJsMember intlGetter(PrStringView name, PrJsNativeFn getter) {
    return {
        .kind = PrJsMemberKind_Accessor,
        .attributes = PrJsAttribute_Configurable,
        .name = name,
        .function = getter,
    };
}

// A class of the binding: its name, the class of its objects' handles, its prototype's members, and for a constructor,
// its steps and the arguments that it takes.
struct IntlClassDesc {
    IntlClass id;
    PrStringView name;
    const PrJsHostClass* hostClass;
    const PrJsMember* members;
    uint32_t memberCount;
    PrJsNativeFn PR_NULLABLE construct;
    uint32_t length;
};

// Makes a class in the realm: a prototype that inherits `parent`, with the members, whose @@toStringTag is
// "Intl.<name>" for a constructor's, and for a constructor, the constructor, with supportedLocalesOf, which `intl`
// holds. The realm's wrappers of the class inherit the prototype.
void intlDefineClass(PrJsRealm* realm, IntlRealm* data, PrJsObject* intl, PrJsObject* parent, const IntlClassDesc& desc);

// GetPrototypeFromConstructor (ecma262/#sec-getprototypefromconstructor) for the class of a call's constructor: the
// prototype property of new.target, or where it is not an object, the class's prototype of new.target's realm; or for a
// call without new, the class's prototype of the call's realm.
bool intlPrototypeFrom(PrJsCall* call, IntlClass id, PrJsObject* PR_NULLABLE* PR_NONNULL out);

// The wrapper of a new object of the class `id`, whose handle `handle` it takes, inheriting `prototype`.
PrJsObject* intlWrap(PrJsRealm* realm, IntlClass id, const PrJsHostClass* hostClass, void* handle,
    PrJsObject* prototype);

// The handle of the call's `this`, an object of `hostClass`, or null after throwing a TypeError that names `method`.
void* PR_NULLABLE intlThis(PrJsCall* call, const PrJsHostClass* hostClass, PrStringView method);

// The function of a getter that returns a bound function (Intl.Collator.prototype.compare and the format getters): the
// function that `object`'s wrapper keeps, which this makes in the call's realm the first time, holding the object, with
// `length` arguments and the steps `fn` (ECMA-402 #sec-intl.numberformat.prototype.format).
PrJsValue intlBoundFunction(PrJsCall* call, PrJsValue object, uint32_t length, PrJsNativeFn fn);

// %Intl%.[[FallbackSymbol]]'s steps, Normative Optional, for a service that a legacy call without new chains to its
// `this` (ECMA-402 #sec-chaindatetimeformat, #sec-chainnumberformat): returns `object`, which the call made, or for a
// `this` that inherits the class's prototype as OrdinaryHasInstance says, the `this`, which then holds `object` under
// the fallback symbol.
bool intlChain(PrJsCall* call, IntlClass id, PrJsValue object);

// The object that `value` is, an object of `hostClass`, or the one that it holds under the fallback symbol for an
// object that inherits the class's prototype (ECMA-402 #sec-unwrapdatetimeformat, #sec-unwrapnumberformat). Writes
// `value` itself for any other, which then fails the caller's check of its class.
bool intlUnwrap(PrJsRealm* realm, IntlClass id, const PrJsHostClass* hostClass, PrJsValue value, PrJsValue* out);

// ---------------------------------------------------------------------------------------------------------------------
// Locales

// The class of Intl.Locale, whose objects are locales that a locale list takes.
extern const PrJsHostClass kIntlLocaleClass;

// An Intl.Locale: its canonical identifier.
struct IntlLocaleObject {
    PrRawString tag;
};

// The default locale of the heap's realms (prIntlJsSetLanguages).
PrIntlLocale intlDefaultLocale(PrJsHeap* heap);

// Sets the user's languages of a heap, which give its default locale.
void intlSetLanguages(PrJsHeap* heap, PrStringView languages);

// Canonical identifiers, each once, in the order that they are first given (ECMA-402 #sec-canonicalizelocalelist).
struct IntlLocaleList {
    RawArray<PrRawString> tags;
    RawArray<PrStringView> views;   // the tags, as the matching of pr/intl.h reads them
};

// Reads the canonical identifiers of `locales` into `out`, which is empty. Returns false, with an exception pending, if
// a locale is not a string or an object, or is not well-formed.
bool intlCanonicalizeLocaleList(PrJsRealm* realm, PrJsValue locales, IntlLocaleList* out);

// Frees the list.
void intlLocaleListReset(IntlLocaleList* list);

// Resolves the locale of a service whose only key is nu (ECMA-402 #sec-resolvelocale): writes the available locale that
// `list` matches, the numbering system of its -u-nu keyword or of `option`, where either names one that writes decimal
// digits, or else the locale's own, and the locale's tag, which keeps the keyword where the numbering system is the
// keyword's. `option` is the null view where the options give none.
void intlResolveNumbering(PrJsHeap* heap, const IntlLocaleList& list, PrStringView option, PrIntlLocale* locale,
    PrNumberingSystem* numbering, PrRawString* tag);

// The locales of the first argument that are available, as an array (ECMA-402 #sec-supportedlocales), after reading the
// localeMatcher option of the second: each constructor's supportedLocalesOf.
bool intlSupportedLocalesOf(void* PR_NULLABLE context, PrJsCall* call);

// ---------------------------------------------------------------------------------------------------------------------
// Options (ECMA-402 #sec-getoption)

// The values of every service's localeMatcher option.
constexpr const char* PR_NONNULL kIntlLocaleMatchers[] = {"lookup", "best fit"};

// Converts `value` to the object that options are read from: undefined stays undefined, and anything else converts by
// ToObject, which throws for null (ECMA-402 #sec-coerceoptionstoobject).
bool intlCoerceOptions(PrJsRealm* realm, PrJsValue value, PrJsValue* out);

// Takes `value` as the object that options are read from: undefined stays undefined, an object is itself, and anything
// else is a TypeError (ECMA-402 #sec-getoptionsobject), as the newer services read their options.
bool intlOptionsObject(PrJsRealm* realm, PrJsValue value, PrJsValue* out);

// Reads the string option `name` (ECMA-402 #sec-getoption), whose text the call's scope holds, and writes whether it is
// given. With `values`, the string must be one of them, or a RangeError is pending, and `*index` is its index.
bool intlStringOption(PrJsRealm* realm, PrJsValue options, PrStringView name, Span<const char* const> values,
    PrStringView* out, bool* given, uint32_t* PR_NULLABLE index = nullptr);

// Reads the string option `name`, one of `values`, and writes its index, or `fallback` if it is not given.
bool intlEnumOption(PrJsRealm* realm, PrJsValue options, PrStringView name, Span<const char* const> values,
    uint32_t fallback, uint32_t* out);

// Reads the boolean option `name`, and writes whether it is given.
bool intlBooleanOption(PrJsRealm* realm, PrJsValue options, PrStringView name, bool* out, bool* given);

// Converts a number option's value (ECMA-402 #sec-defaultnumberoption): `fallback` for undefined, or the floor of the
// value, which must be from `minimum` to `maximum` or a RangeError is pending. A fallback of -1 is no value.
bool intlDefaultNumberOption(PrJsRealm* realm, PrJsValue value, PrStringView name, int32_t minimum, int32_t maximum,
    int32_t fallback, int32_t* out);

// Reads the number option `name` (ECMA-402 #sec-getnumberoption).
bool intlNumberOption(PrJsRealm* realm, PrJsValue options, PrStringView name, int32_t minimum, int32_t maximum,
    int32_t fallback, int32_t* out);

// Throws a RangeError for an option whose value is not well-formed, and returns false.
bool intlInvalidOption(PrJsRealm* realm, PrStringView name, PrStringView value);

// ---------------------------------------------------------------------------------------------------------------------
// Values

// Throws an error of `kind` whose message is `parts` joined, and returns false.
template <typename... Parts>
bool intlThrow(PrJsRealm* realm, PrJsErrorKind kind, Parts... parts) {
    PrTextBuffer text = {};
    (prTextBufferAppend(&text, PrStringView(parts)), ...);
    bool ok = prJsThrowError(realm, kind, prTextBufferView(&text));
    prTextBufferReset(&text);
    return ok;
}

// A new ordinary object of the realm, as a result of resolvedOptions or formatToParts is, in the current scope.
PrJsObject* intlObject(PrJsRealm* realm);

// Defines a data property of a new object, as CreateDataPropertyOrThrow does on an object that takes it.
void intlDefine(PrJsRealm* realm, PrJsObject* object, PrStringView name, PrJsValue value);
void intlDefineString(PrJsRealm* realm, PrJsObject* object, PrStringView name, PrStringView text);

// Returns an array of the strings of `strings`.
PrJsValue intlStringArray(PrJsRealm* realm, Span<const PrStringView> strings);

// Returns an array of a formatted value's parts, each an object with its type and its value, its unit where it has one,
// and its source where `sources` is set.
PrJsValue intlPartsArray(PrJsRealm* realm, const PrIntlFormatted& formatted, bool sources);

// Sets the call's result to a string of `text`, and returns true.
bool intlReturnText(PrJsCall* call, PrStringView text);

// Sets the call's result to a formatted value: its text, or its parts with `sources` where `toParts` is set.
bool intlReturnFormatted(PrJsCall* call, const PrIntlFormatted& formatted, bool toParts, bool sources);

// The prototype property of the realm's global constructor `constructor`, or null.
PrJsObject* PR_NULLABLE intlBuiltinPrototype(PrJsRealm* realm, PrStringView constructor);

// Replaces the realm's builtin method `name` of the prototype of the global constructor `constructor` with a function
// of `length` arguments and the steps `fn`, holding `held` (prJsObjectCreateFunctionHolding).
void intlReplaceMethod(PrJsRealm* realm, PrStringView constructor, PrStringView name, uint32_t length, PrJsNativeFn fn,
    void* PR_NULLABLE context, PrJsValue held);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
