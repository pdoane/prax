// A toolkit for exposing C functions as the members of host classes (prJsRealmDefineClass).
//
// jsAttribute, jsOperation, jsStaticOperation and jsConstant build the member table of a class. jsBind generates a
// native function from a C function and the types of its arguments and result. The generated function reads `this` as a
// host object, converts the arguments in order, calls the C function, and converts the result. If the C function
// returns a failure status, the generated function throws the matching exception.
//
// Each type is a tag that a JsType specialization converts. A layer such as Web IDL's (webidl_js_binding.h) defines the
// tags for its type system. The type of a host object is a traits struct:
//
//     struct NodeTraits {
//         using Native = PrDomNode*;
//         static const PrJsHostClass* hostClass();                  // constexpr for kJsHandleGetter
//         static PrDomNode* fromHandle(void* handle);               // a wrapper's handle
//         static void* toHandle(PrDomNode* node);                   // the handle of a kJsHandleGetter result
//         static PrJsValue toValue(void* PR_NULLABLE context, PrDomNode* PR_NULLABLE node);
//         static void release(PrDomNode* node);                     // for a JsNew<NodeTraits> result
//         static bool throwStatus(PrJsCall* call, PrStatus status); // for a call that returns a status
//     };

#pragma once

#include "pr/js.h"
#include "pr/js_class.h"
#include "pr/status.h"
#include "pr/type_traits.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr {

// The conversion of the type T: an Argument that reads a value into its Native, which it holds until the call returns,
// and a result that converts a Native back, or an Owned form of it that a call writes, which the result frees. A host
// object's traits are a type of their own (JsHostObject).
template <typename T>
struct JsType;

// ---------------------------------------------------------------------------------------------------------------------
// Members

// An attribute: an accessor on the prototype. Without a setter, the attribute is read-only.
constexpr PrJsMember jsAttribute(PrStringView name, PrJsNativeFn getter, PrJsNativeFn PR_NULLABLE setter = nullptr,
        PrJsMemberFlags flags = 0) {
    return {
        .kind = PrJsMemberKind_Accessor,
        .attributes = PrJsAttribute_Accessor,
        .flags = flags,
        .name = name,
        .function = getter,
        .setter = setter,
    };
}

// A [LegacyUnforgeable] attribute (webidl/#LegacyUnforgeable): an accessor that cannot be configured, which is each
// object's own (PrJsMemberPlace_Instance).
constexpr PrJsMember jsUnforgeableAttribute(PrStringView name, PrJsNativeFn getter, PrJsNativeFn PR_NULLABLE setter = nullptr,
        PrJsMemberFlags flags = 0) {
    PrJsMember member = jsAttribute(name, getter, setter, flags);
    member.attributes = PrJsAttribute_Enumerable;
    member.place = PrJsMemberPlace_Instance;
    return member;
}

// A name that a template takes as an argument, from a string literal.
template <size_t N>
struct JsName {
    char text[N];

    constexpr JsName(const char (&literal)[N]) {
        for (size_t i = 0; i < N; ++i)
            text[i] = literal[i];
    }

    constexpr PrStringView view() const {
        return {text, N - 1};
    }
};

// The setter of a [PutForwards] attribute (webidl/#PutForwards) whose getter is `Getter`, which sets `Forward` on the
// attribute's object as Set(Q, Forward, V, false) does. The getter reads `this`, as the interface's, and the object.
template <PrJsNativeFn Getter, JsName Forward>
bool jsPutForwards(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsValue value = prJsCallArg(call, 0);
    if (!Getter(context, call))
        return false;
    PrJsValue target = prJsCallResult(call);
    if (prJsValueObject(target) == nullptr)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "the attribute's value is not an object");
    return prJsValueSetProperty(realm, target, Forward.view(), value, false) && prJsCallReturn(call, prJsUndefined());
}

// An operation: a method on the prototype that requires `length` arguments.
constexpr PrJsMember jsOperation(PrStringView name, uint32_t length, PrJsNativeFn function, PrJsMemberFlags flags = 0) {
    return {
        .kind = PrJsMemberKind_Method,
        .attributes = PrJsAttribute_All,
        .flags = PrJsMemberFlags(PrJsMemberFlag_RequiresArguments | flags),
        .name = name,
        .function = function,
        .length = length,
    };
}

// A [LegacyUnforgeable] operation (webidl/#LegacyUnforgeable): a method that can be neither written nor configured,
// which is each object's own (PrJsMemberPlace_Instance).
constexpr PrJsMember jsUnforgeableOperation(PrStringView name, uint32_t length, PrJsNativeFn function,
        PrJsMemberFlags flags = 0) {
    PrJsMember member = jsOperation(name, length, function);
    member.flags = PrJsMemberFlags(member.flags | flags);
    member.attributes = PrJsAttribute_Enumerable;
    member.place = PrJsMemberPlace_Instance;
    return member;
}

// An Instance data property of a realm's intrinsic value (PrJsMemberKind_Intrinsic), which can be neither written,
// enumerated nor configured, keyed by `name`, or by a well-known symbol.
constexpr PrJsMember jsUnforgeableIntrinsic(PrStringView name, PrJsIntrinsic intrinsic) {
    return {
        .kind = PrJsMemberKind_Intrinsic,
        .attributes = 0,
        .place = PrJsMemberPlace_Instance,
        .name = name,
        .intrinsic = intrinsic,
    };
}
constexpr PrJsMember jsUnforgeableIntrinsic(PrJsWellKnownSymbol symbol, PrJsIntrinsic intrinsic) {
    return {
        .kind = PrJsMemberKind_Intrinsic,
        .attributes = 0,
        .flags = PrJsMemberFlag_Symbol,
        .place = PrJsMemberPlace_Instance,
        .intrinsic = intrinsic,
        .symbol = symbol,
    };
}

// An attribute whose getter returns a host object, with the getter's fast form (PrJsHandleGetter, kJsHandleGetter).
constexpr PrJsMember jsHandleAttribute(PrStringView name, PrJsNativeFn getter, const PrJsHandleGetter* fast) {
    PrJsMember attribute = jsAttribute(name, getter);
    attribute.handleGetter = fast;
    return attribute;
}

// A static operation: a method on the constructor.
constexpr PrJsMember jsStaticOperation(PrStringView name, uint32_t length, PrJsNativeFn function) {
    PrJsMember operation = jsOperation(name, length, function);
    operation.place = PrJsMemberPlace_Constructor;
    return operation;
}

// A static attribute: a read-only accessor on the constructor.
constexpr PrJsMember jsStaticAttribute(PrStringView name, PrJsNativeFn getter) {
    PrJsMember attribute = jsAttribute(name, getter);
    attribute.place = PrJsMemberPlace_Constructor;
    return attribute;
}

// A constant: a read-only number on both the constructor and the prototype.
constexpr PrJsMember jsConstant(PrStringView name, double value) {
    return {
        .kind = PrJsMemberKind_Number,
        .attributes = PrJsAttribute_Enumerable,
        .place = PrJsMemberPlace_Both,
        .name = name,
        .number = value,
    };
}

// A class named `name` that derives from `parent` and otherwise treats its handles as `handles` does. Its wrappers keep
// a pointer to it, and every realm's members check their receiver against it, so a binding makes it once for the
// process and every realm shares it: a wrapper outlives the realm that made it, and script hands it to other realms.
constexpr PrJsHostClass jsDerivedClass(const PrJsHostClass& handles, const PrJsHostClass* parent, PrStringView name) {
    PrJsHostClass hostClass = handles;
    hostClass.name = name;
    hostClass.parent = parent;
    return hostClass;
}

// Calls prJsRealmExtendClass with every member of an array.
template <uint32_t N>
void jsExtendClass(PrJsRealm* realm, PrStringView name, const PrJsMember (&members)[N], void* PR_NULLABLE context) {
    prJsRealmExtendClass(realm, name, members, N, context);
}

// The value that `wrapper` keeps as its internal value `internal`: what `make(realm)` returns the first time that it is
// read, which the wrapper then keeps, as a [SameObject] attribute's value is (webidl/#SameObject). `realm` is the
// wrapper's, so that the value is of the realm of what keeps it, whichever realm's function reads it first.
template <typename Make>
PrJsValue jsSameObject(PrJsObject* wrapper, uint32_t internal, Make make) {
    PrJsValue value = prJsWrapperInternal(wrapper, internal);
    if (prJsValueIsUndefined(value)) {
        PrJsRealm* realm = prJsWrapperRealm(wrapper);
        PR_ASSERT(realm != nullptr);
        value = make(realm);
        prJsWrapperSetInternal(wrapper, internal, value);
    }
    return value;
}

// ---------------------------------------------------------------------------------------------------------------------
// Maplike and setlike interfaces (webidl/#js-maplike, webidl/#js-setlike)
//
// A wrapper of such an interface keeps its backing map or set (webidl/#dfn-map-entries) as an internal value, which
// holds the values of the host's entries. A `Backing` function brings it up to date with the host's entries for the
// call's `this` (prJsCollectionAssign), and returns it, or returns null after throwing. The members below run the
// builtins' steps on it, so that iteration sees the changes that the interface's own methods make as it runs.

// The backing map or set that `wrapper` keeps as its internal value `internal`, which this makes at its first use, of
// the wrapper's realm (jsSameObject).
inline PrJsObject* jsBacking(PrJsObject* wrapper, uint32_t internal, bool map) {
    return prJsValueObject(jsSameObject(wrapper, internal,
        [&](PrJsRealm* home) { return prJsObjectValue(map ? prJsObjectCreateMap(home) : prJsObjectCreateSet(home)); }));
}

using JsBackingFn = PrJsObject* PR_NULLABLE (*)(void* PR_NULLABLE context, PrJsCall* call);

// size
template <JsBackingFn Backing>
bool jsCollectionSize(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsObject* backing = Backing(context, call);
    if (backing == nullptr)
        return false;
    return prJsCallReturn(call, prJsNumber(prJsCollectionSize(backing)));
}

// entries, keys and values, by `Kind`.
template <JsBackingFn Backing, PrJsIterationKind Kind>
bool jsCollectionIterate(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsObject* backing = Backing(context, call);
    if (backing == nullptr)
        return false;
    return prJsCallReturn(call, prJsObjectValue(prJsObjectCreateCollectionIterator(prJsCallRealm(call), backing, Kind)));
}

// forEach, which passes the interface's object to the callback in place of the backing map or set.
template <JsBackingFn Backing>
bool jsCollectionForEach(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsObject* backing = Backing(context, call);
    return backing != nullptr &&
        prJsCollectionForEach(prJsCallRealm(call), backing, prJsCallArg(call, 0), prJsCallArg(call, 1),
            prJsCallThis(call));
}

// The members that read a maplike's or a setlike's entries: size, entries, keys, values and forEach.
template <JsBackingFn Backing>
constexpr PrJsMember kJsCollectionReaders[] = {
    jsAttribute("size", jsCollectionSize<Backing>),
    jsOperation("entries", 0, jsCollectionIterate<Backing, PrJsIterationKind_Entries>),
    jsOperation("keys", 0, jsCollectionIterate<Backing, PrJsIterationKind_Keys>),
    jsOperation("values", 0, jsCollectionIterate<Backing, PrJsIterationKind_Values>),
    jsOperation("forEach", 1, jsCollectionForEach<Backing>),
};

// Gives the interface `name`, which the realm defines, the members that read its entries, and its @@iterator, which is
// entries for a maplike and values for a setlike (webidl/#es-maplike, webidl/#es-setlike). A setlike's keys is a
// function of its own, which iterates over the same values.
template <JsBackingFn Backing>
void jsExtendCollection(PrJsRealm* realm, PrStringView name, bool map, void* PR_NULLABLE context) {
    jsExtendClass(realm, name, kJsCollectionReaders<Backing>, context);
    PrJsHeap* heap = prJsRealmHeap(realm);
    // A maplike or setlike interface has a prototype, which takes the members.
    PrJsObject* prototype = prJsRealmClassPrototype(realm, name);
    PR_ASSERT(prototype != nullptr);
    PrJsValue iterator = prJsObjectOwnProperty(heap, prototype, map ? "entries" : "values");
    prJsObjectDefineSymbol(heap, prototype, PrJsWellKnownSymbol_Iterator, iterator,
        PrJsAttribute_Writable | PrJsAttribute_Configurable);
}

// ---------------------------------------------------------------------------------------------------------------------
// Conversions

// The result of a member that returns nothing.
struct JsUndefined {};

// JsUndefined converts nothing.
template <>
struct JsType<JsUndefined> {};

// Throws a TypeError that a value is not an object of `className`, and returns false.
inline bool jsThrowNotObject(PrJsCall* call, PrStringView className) {
    PrRawString text = prRawStringCopy("the argument is not ");
    char first = className.size != 0 ? className.data[0] : '\0';
    bool vowel = first == 'A' || first == 'E' || first == 'I' || first == 'O' || first == 'U';
    prRawStringAppend(&text, vowel ? "an " : "a ");
    prRawStringAppend(&text, className);
    bool ok = prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, prRawStringView(&text));
    prRawStringReset(&text);
    return ok;
}

// A host object of the traits T, which is its wrapper's handle, or for a nullable one also null or undefined.
template <typename T, bool Nullable>
struct JsHostObject {
    using Native = typename T::Native;
    struct Argument {
        Native value;
        bool read(PrJsCall* call, PrJsValue input) {
            if (Nullable && (prJsValueIsNull(input) || prJsValueIsUndefined(input))) {
                value = nullptr;
                return true;
            }
            void* handle = prJsValueHandle(input, T::hostClass());
            if (handle == nullptr)
                return jsThrowNotObject(call, T::hostClass()->name);
            value = T::fromHandle(handle);
            return true;
        }
        Native native() const {
            return value;
        }
        void reset() {}
    };
    static PrJsValue result(void* PR_NULLABLE context, PrJsCall*, Native value) {
        return T::toValue(context, value);
    }
};

// A host object of the traits T.
template <typename T>
struct JsType : JsHostObject<T, false> {};

// A host object that the call made, with a reference that its wrapper takes the place of.
template <typename T>
struct JsNew {};

// A JsNew result, whose reference the traits release once the wrapper holds its own.
template <typename T>
struct JsType<JsNew<T>> {
    using Native = typename T::Native;
    static PrJsValue result(void* PR_NULLABLE context, PrJsCall*, Native value) {
        PrJsValue wrapped = T::toValue(context, value);
        T::release(value);
        return wrapped;
    }
};

namespace js_binding {

// Converts the arguments from `index` on, and then runs `steps` with the converted values.
template <typename... Args>
struct Convert;

// No argument left: the steps run.
template <>
struct Convert<> {
    template <typename Steps, typename... Values>
    static bool run(PrJsCall*, uint32_t, Steps& steps, Values... values) {
        return steps(values...);
    }
};

// The next argument, which converts before those after it, and is reset once the steps have run.
template <typename First, typename... Rest>
struct Convert<First, Rest...> {
    template <typename Steps, typename... Values>
    static bool run(PrJsCall* call, uint32_t index, Steps& steps, Values... values) {
        typename JsType<First>::Argument argument{};
        bool ok = argument.read(call, prJsCallArg(call, index)) &&
            Convert<Rest...>::run(call, index + 1, steps, values..., argument.native());
        argument.reset();
        return ok;
    }
};

// Calls `Fn` with the converted values, and sets the call's result. A status that is not Ok throws as `Errors` says.
template <auto Fn, typename Result, typename Errors, typename... Values>
bool invoke(void* PR_NULLABLE context, PrJsCall* call, Values... values) {
    if constexpr (requires { typename JsType<Result>::Native; }) {
        using Native = typename JsType<Result>::Native;
        if constexpr (requires(Native* out) { Fn(values..., out); }) {
            Native out = {};
            PrStatus status = Fn(values..., &out);
            if (status != PrStatus_Ok)
                return Errors::throwStatus(call, status);
            prJsCallReturn(call, JsType<Result>::result(context, call, out));
        } else if constexpr (requires(typename JsType<Result>::Owned* out) { Fn(values..., out); }) {
            typename JsType<Result>::Owned out = {};
            PrStatus status = Fn(values..., &out);
            if (status != PrStatus_Ok)
                return Errors::throwStatus(call, status);
            prJsCallReturn(call, JsType<Result>::result(context, call, out));
        } else {
            prJsCallReturn(call, JsType<Result>::result(context, call, Fn(values...)));
        }
        return true;
    } else if constexpr (isSame<decltype(Fn(values...)), PrStatus>) {
        PrStatus status = Fn(values...);
        return status == PrStatus_Ok || Errors::throwStatus(call, status);
    } else {
        Fn(values...);
        return true;
    }
}

} // namespace js_binding

// The native function whose steps are `Fn`, called with `this` as a host object of `This` and the converted arguments
// of the types `Args`, in order. `Result` is the type that it returns, or JsUndefined. `Fn` returns the result's
// Native, or nothing, or a PrStatus, which `This` throws for, after which an out pointer that it writes the Native to
// follows its arguments if the function returns a value.
template <auto Fn, typename Result, typename This, typename... Args>
bool jsBind(void* PR_NULLABLE context, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, This::hostClass());
    if (handle == nullptr)
        return false;
    typename This::Native target = This::fromHandle(handle);
    auto steps = [&](auto... values) {
        return js_binding::invoke<Fn, Result, This>(context, call, target, values...);
    };
    return js_binding::Convert<Args...>::run(call, 0, steps);
}

// A setter, whose steps `Fn` take the value of the type `Value`.
template <auto Fn, typename This, typename Value>
bool jsBindSetter(void* PR_NULLABLE context, PrJsCall* call) {
    return jsBind<Fn, JsUndefined, This, Value>(context, call);
}

// The fast form of a getter whose steps `Fn` take a host object of `This` and return one of `Result`, or null: the
// handle of what `Fn` returns, which Result::toHandle gives. Both traits name their classes as constants.
template <auto Fn, typename Result, typename This>
constexpr PrJsHandleGetter kJsHandleGetter = {
    .thisClass = This::hostClass(),
    .resultClass = Result::hostClass(),
    .fn = [](void* handle) -> void* {
        typename Result::Native result = Fn(This::fromHandle(handle));
        return result != nullptr ? Result::toHandle(result) : nullptr;
    },
};

// A function whose steps `Fn` take no object, and whose statuses `Errors` throws for.
template <auto Fn, typename Result, typename Errors, typename... Args>
bool jsBindStatic(void* PR_NULLABLE context, PrJsCall* call) {
    auto steps = [&](auto... values) { return js_binding::invoke<Fn, Result, Errors>(context, call, values...); };
    return js_binding::Convert<Args...>::run(call, 0, steps);
}

} // namespace pr

PR_ASSUME_NONNULL_END
