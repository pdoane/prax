// Web IDL support for lib/js's binding toolkit (js_binding.h). It defines a tag for each IDL type, which converts
// values by Web IDL's rules, and WebIdlJsTraits, a base for traits structs that throws a DOMException for each failure
// status.
//
// webidl - https://webidl.spec.whatwg.org/

#pragma once

#include "pr/js.h"
#include "pr/js_binding.h"
#include "pr/raw_string.h"
#include "pr/status.h"
#include "pr/string_view.h"
#include "pr/type_traits.h"
#include "pr/webidl_js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr {

// ---------------------------------------------------------------------------------------------------------------------
// Exceptions

// Throws the DOMException that names a status that a call returned (webidl/#dfn-error-names-table), or an
// OperationError for a status that names none, and returns false.
bool webIdlJsThrowStatus(PrJsCall* call, PrStatus status);

// ---------------------------------------------------------------------------------------------------------------------
// Types
//
// The IDL types that members take and return, each a tag whose JsType converts it. An interface type is the traits of
// its objects (js_binding.h); a nullable one is idl::Nullable of them.

// The conversions of the primitive types, which throw what their ECMAScript conversions throw.
bool webIdlJsToBoolean(PrJsRealm* realm, PrJsValue value, bool* out);
bool webIdlJsToInteger(PrJsRealm* realm, PrJsValue value, uint32_t bits, bool isSigned, double* out);
bool webIdlJsToDouble(PrJsRealm* realm, PrJsValue value, bool restricted, double* out);

// Converts a value to a DOMString (webidl/#es-DOMString), or with `usv` to a USVString (webidl/#es-USVString): the
// string's own text, which the current scope keeps, or for a USVString with lone surrogates, `scalars`, which holds
// their replacements, and which the caller resets. `scalars` is null unless it holds them.
bool webIdlJsToString(PrJsRealm* realm, PrJsValue value, bool usv, PrStringView* out, PrRawString* scalars);

// Converts a value to a USVString (webidl/#es-USVString), whose text the current scope keeps, as a member that converts
// several strings, such as the pairs of a record, keeps them.
bool webIdlJsToUsvString(PrJsRealm* realm, PrJsValue value, PrStringView* out);

// Converts a value to a ByteString (webidl/#es-ByteString): a string whose code units are each at most 0xFF, a byte
// each. Throws a TypeError for any other. The bytes are the string's own text if it is ASCII, which the current scope
// keeps, or else `bytes`, which the caller resets.
bool webIdlJsToByteString(PrJsRealm* realm, PrJsValue value, PrStringView* out, PrRawString* bytes);

// Converts a value to the BufferSource member of a union (webidl/#es-union), which its bytes give (prJsValueBytes), and
// sets `*buffer`. A SharedArrayBuffer or a view of one throws a TypeError, as its conversion to ArrayBuffer does
// (webidl/#js-buffer-source-types), and any other value leaves `*buffer` false, for the caller to convert to the
// union's other member types.
bool webIdlJsUnionBufferSource(PrJsRealm* realm, PrJsValue value, PrByteView* out, bool* buffer);

// Converts a value to the sequence type of a union whose only object type that is the sequence (webidl/#es-union): an
// object with an @@iterator iterates as prJsValueSequence does, with `item` for each value, and sets `*sequence`. Any
// other value leaves `*sequence` false, for the caller to convert to the union's other member type.
bool webIdlJsUnionSequence(PrJsRealm* realm, PrJsValue value, bool (*item)(void* PR_NULLABLE context, PrJsValue value),
    void* PR_NULLABLE context, bool* sequence);

// Returns a promise of the realm that waits for all of `promises` (webidl/#wait-for-all): it fulfills with an array of
// their values, in order, once each has fulfilled, or rejects with the reason of the first that rejects. No then of
// script's is called. The promise is in the current scope.
PrJsObject* webIdlJsWaitForAll(PrJsRealm* realm, PrJsObject* PR_NONNULL const* PR_NULLABLE promises, uint32_t count);

// A ByteString that webIdlJsToByteString converts, whose bytes, where it holds its own, reset frees.
struct WebIdlJsByteString {
    PrStringView view;
    PrRawString bytes;

    bool read(PrJsRealm* realm, PrJsValue value) {
        return webIdlJsToByteString(realm, value, &view, &bytes);
    }
    void reset() {
        prRawStringReset(&bytes);
    }
};

// The string whose code units are `bytes`, each byte one (infra/#isomorphic-decode), in the current scope.
PrJsValue webIdlJsByteString(PrJsRealm* realm, PrStringView bytes);

namespace idl {

// The types that have no Native form of their own beyond a C type: any value, and the primitives.
struct Any {};
struct Boolean {};
struct Short {};
struct Long {};
struct UnsignedLong {};
struct UnsignedShort {};
struct Double {};
struct DomString {};
struct UsvString {};

// A type of which null is also a value: a nullable DOMString is the null view, and a nullable interface null.
template <typename T>
struct Nullable {};

// An optional argument without a default, which is the null view for a DOMString that is not passed.
template <typename T>
struct Optional {};

// A [LegacyNullToEmptyString] DOMString, for which null is the empty string (webidl/#LegacyNullToEmptyString).
struct NullToEmptyString {};

} // namespace idl

// any, which is the value itself.
template <>
struct JsType<idl::Any> {
    using Native = PrJsValue;
    struct Argument {
        PrJsValue value;
        bool read(PrJsCall*, PrJsValue input) {
            value = input;
            return true;
        }
        PrJsValue native() const {
            return value;
        }
        void reset() {}
    };
    static PrJsValue result(void* PR_NULLABLE, PrJsCall*, PrJsValue value) {
        return value;
    }
};

// boolean, which ToBoolean converts.
template <>
struct JsType<idl::Boolean> {
    using Native = bool;
    struct Argument {
        bool value;
        bool read(PrJsCall* call, PrJsValue input) {
            return webIdlJsToBoolean(prJsCallRealm(call), input, &value);
        }
        bool native() const {
            return value;
        }
        void reset() {}
    };
    static PrJsValue result(void* PR_NULLABLE, PrJsCall*, bool value) {
        return prJsBool(value);
    }
};

// The integer types convert as ConvertToInt does without [EnforceRange] or [Clamp]
// (webidl/#abstract-opdef-converttoint).
template <typename T, uint32_t Bits, bool Signed>
struct WebIdlJsInteger {
    using Native = T;
    struct Argument {
        T value;
        bool read(PrJsCall* call, PrJsValue input) {
            double number = 0;
            if (!webIdlJsToInteger(prJsCallRealm(call), input, Bits, Signed, &number))
                return false;
            value = T(number);
            return true;
        }
        T native() const {
            return value;
        }
        void reset() {}
    };
    static PrJsValue result(void* PR_NULLABLE, PrJsCall*, T value) {
        return prJsNumber(double(value));
    }
};

// short, long, unsigned long and unsigned short.
template <>
struct JsType<idl::Short> : WebIdlJsInteger<int16_t, 16, true> {};
template <>
struct JsType<idl::Long> : WebIdlJsInteger<int32_t, 32, true> {};
template <>
struct JsType<idl::UnsignedLong> : WebIdlJsInteger<uint32_t, 32, false> {};
template <>
struct JsType<idl::UnsignedShort> : WebIdlJsInteger<uint16_t, 16, false> {};

// double, which is finite (webidl/#es-double).
template <>
struct JsType<idl::Double> {
    using Native = double;
    struct Argument {
        double value;
        bool read(PrJsCall* call, PrJsValue input) {
            return webIdlJsToDouble(prJsCallRealm(call), input, true, &value);
        }
        double native() const {
            return value;
        }
        void reset() {}
    };
    static PrJsValue result(void* PR_NULLABLE, PrJsCall*, double value) {
        return prJsNumber(value);
    }
};

// A DOMString, which is a view of the text of its argument, as WTF-8; a USVString's text has no lone surrogates.
template <bool Usv>
struct WebIdlJsString {
    using Native = PrStringView;
    using Owned = PrRawString;
    struct Argument {
        PrStringView text;
        PrRawString scalars;
        bool read(PrJsCall* call, PrJsValue input) {
            return webIdlJsToString(prJsCallRealm(call), input, Usv, &text, &scalars);
        }
        PrStringView native() const {
            return text;
        }
        void reset() {
            prRawStringReset(&scalars);
        }
    };
    static PrJsValue result(void* PR_NULLABLE, PrJsCall* call, PrStringView text) {
        return prJsString(prJsRealmHeap(prJsCallRealm(call)), text);
    }
    static PrJsValue result(void* PR_NULLABLE context, PrJsCall* call, PrRawString text) {
        PrJsValue value = result(context, call, prRawStringView(&text));
        prRawStringReset(&text);
        return value;
    }
};

// DOMString and USVString.
template <>
struct JsType<idl::DomString> : WebIdlJsString<false> {};
template <>
struct JsType<idl::UsvString> : WebIdlJsString<true> {};

// A nullable DOMString: null is the null view.
template <>
struct JsType<idl::Nullable<idl::DomString>> {
    using Native = PrStringView;
    using Owned = PrRawString;
    struct Argument {
        PrStringView text;
        PrRawString scalars;
        bool read(PrJsCall* call, PrJsValue input) {
            return prJsValueIsNull(input) || prJsValueIsUndefined(input) ||
                webIdlJsToString(prJsCallRealm(call), input, false, &text, &scalars);
        }
        PrStringView native() const {
            return text;
        }
        void reset() {
            prRawStringReset(&scalars);
        }
    };
    static PrJsValue result(void* PR_NULLABLE context, PrJsCall* call, PrStringView text) {
        return text.data != nullptr ? JsType<idl::DomString>::result(context, call, text) : prJsNull();
    }
    static PrJsValue result(void* PR_NULLABLE context, PrJsCall* call, PrRawString text) {
        PrJsValue value = result(context, call, prRawStringView(&text));
        prRawStringReset(&text);
        return value;
    }
};

// An optional DOMString, which is the null view when the argument is undefined, as it is when it is not passed.
template <>
struct JsType<idl::Optional<idl::DomString>> {
    using Native = PrStringView;
    struct Argument {
        PrStringView text;
        PrRawString scalars;
        bool read(PrJsCall* call, PrJsValue input) {
            return prJsValueIsUndefined(input) || webIdlJsToString(prJsCallRealm(call), input, false, &text, &scalars);
        }
        PrStringView native() const {
            return text;
        }
        void reset() {
            prRawStringReset(&scalars);
        }
    };
};

// A [LegacyNullToEmptyString] DOMString.
template <>
struct JsType<idl::NullToEmptyString> {
    using Native = PrStringView;
    struct Argument {
        PrStringView text;
        PrRawString scalars;
        bool read(PrJsCall* call, PrJsValue input) {
            if (!prJsValueIsNull(input))
                return webIdlJsToString(prJsCallRealm(call), input, false, &text, &scalars);
            text = "";
            return true;
        }
        PrStringView native() const {
            return text;
        }
        void reset() {
            prRawStringReset(&scalars);
        }
    };
};

// A nullable host object, which is also null.
template <typename T>
struct JsType<idl::Nullable<T>> : JsHostObject<T, true> {};

// The traits base of an interface's objects, whose calls' statuses throw the DOMExceptions that name them.
struct WebIdlJsTraits {
    static bool throwStatus(PrJsCall* call, PrStatus status) {
        return webIdlJsThrowStatus(call, status);
    }
};

} // namespace pr

PR_ASSUME_NONNULL_END
