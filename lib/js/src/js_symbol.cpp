// Symbol: symbols with descriptions, the registry of Symbol.for (ecma262/#sec-symbol.for), and the symbols that the
// language names.
//
// ecma262 - https://tc39.es/ecma262/#sec-symbol-objects

#include "js/src/js_symbol.h"

#include "pr/count_of.h"

#include "js/src/js_interp.h"

namespace pr_impl {

namespace {

// The well-known symbols' names, as their descriptions and their properties of Symbol give them, by JsWellKnown.
constexpr PrStringView kWellKnownNames[] = {
    "asyncDispose", "asyncIterator", "dispose", "hasInstance", "isConcatSpreadable", "iterator", "match", "matchAll",
    "replace", "search", "species", "split", "toPrimitive", "toStringTag", "unscopables",
};
static_assert(countOf(kWellKnownNames) == JsWellKnown_Count);

bool result(JsCallInfo* call, PrJsValue value) {
    call->result = value;
    return true;
}

// ThisSymbolValue (ecma262/#sec-thissymbolvalue): the symbol of a receiver that is one, or a Symbol object.
bool thisSymbol(JsCallInfo* call, JsSymbol** out) {
    *out = jsSymbolOf(call->receiver);
    if (*out == nullptr) {
        JsObject* object = jsObjectOf(call->receiver);
        if (object != nullptr && object->objectClass == JsObjectClass_Symbol)
            *out = jsSymbolOf(jsAs<JsInternalObject>(object)->primitive);
    }
    if (*out == nullptr)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the receiver is not a symbol");
    return true;
}

// Symbol (ecma262/#sec-symbol-description).
bool symbolConstruct(JsCallInfo* call) {
    if (call->construct)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "Symbol is not a constructor");
    JsString* description = nullptr;
    if (!jsIsUndefined(jsArg(call, 0)) && !jsToString(call->realm, jsArg(call, 0), &description))
        return false;
    return result(call, jsCellValue(jsSymbolCreate(call->heap, description)));
}

// Symbol.for (ecma262/#sec-symbol.for).
bool symbolFor(JsCallInfo* call) {
    JsHeap* heap = call->heap;
    JsString* key = nullptr;
    if (!jsToString(call->realm, jsArg(call, 0), &key))
        return false;
    // The registry is made when a program first registers a symbol.
    if (heap->symbolRegistry == nullptr)
        heap->symbolRegistry = jsObjectCreate(heap, nullptr, JsObjectClass_Plain);
    JsKey registryKey = jsKeyOf(heap, key);
    JsProperty found = jsFindOwn(heap, heap->symbolRegistry, registryKey);
    if (found.value != nullptr)
        return result(call, *found.value);
    JsSymbol* symbol = jsSymbolCreate(heap, key);
    symbol->registered = true;
    jsDefineOwn(heap, heap->symbolRegistry, registryKey, jsCellValue(symbol), JsPropertyFlag_Default);
    return result(call, jsCellValue(symbol));
}

// Symbol.keyFor (ecma262/#sec-symbol.keyfor).
bool symbolKeyFor(JsCallInfo* call) {
    JsSymbol* symbol = jsSymbolOf(jsArg(call, 0));
    if (symbol == nullptr)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "Symbol.keyFor takes a symbol");
    return result(call, symbol->registered ? jsCellValue(symbol->description) : kJsUndefined);
}

// Symbol.prototype.toString (ecma262/#sec-symbol.prototype.tostring).
bool symbolToString(JsCallInfo* call) {
    JsSymbol* symbol = nullptr;
    return thisSymbol(call, &symbol) && result(call, jsCellValue(jsSymbolDescriptiveString(call->heap, symbol)));
}

// Symbol.prototype.valueOf (ecma262/#sec-symbol.prototype.valueof).
bool symbolValueOf(JsCallInfo* call) {
    JsSymbol* symbol = nullptr;
    return thisSymbol(call, &symbol) && result(call, jsCellValue(symbol));
}

bool symbolDescription(JsCallInfo* call) {
    JsSymbol* symbol = nullptr;
    if (!thisSymbol(call, &symbol))
        return false;
    return result(call, symbol->description != nullptr ? jsCellValue(symbol->description) : kJsUndefined);
}

} // namespace

JsString* jsSymbolDescriptiveString(JsHeap* heap, const JsSymbol* symbol) {
    if (symbol->description == nullptr)
        return jsStringFromText(heap, "Symbol()");
    return jsStringAffix(heap, "Symbol(", symbol->description, ")");
}

void jsSymbolHeapInit(JsHeap* heap) {
    heap->stackName = jsSymbolCreate(heap, jsStringFromText(heap, "stack"));
    heap->stackName->isPrivate = true;
    heap->locationName = jsSymbolCreate(heap, jsStringFromText(heap, "location"));
    heap->locationName->isPrivate = true;
    for (uint32_t i = 0; i < JsWellKnown_Count; ++i) {
        PrRawString description = prRawStringCopy("Symbol.");
        prRawStringAppend(&description, kWellKnownNames[i]);
        heap->wellKnown[i] = jsSymbolCreate(heap, jsStringFromText(heap, prRawStringView(&description)));
        prRawStringReset(&description);
    }
}

void jsSymbolInit(JsRealm* realm) {
    JsHeap* heap = realm->heap;
    JsObject* prototype = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Plain);
    realm->symbolPrototype = prototype;
    JsObject* constructor = jsNativeCreate(realm, "Symbol", 0, symbolConstruct);
    constructor->isConstructor = true;
    jsDefineOwn(heap, constructor, jsKeyName(heap->namePrototype), jsCellValue(prototype), 0);
    jsDefineOwn(heap, prototype, jsKeyName(heap->nameConstructor), jsCellValue(constructor), JsPropertyFlag_Hidden);
    jsDefineNamed(realm, realm->global, "Symbol", jsCellValue(constructor), JsPropertyFlag_Hidden);
    for (uint32_t i = 0; i < JsWellKnown_Count; ++i)
        jsDefineNamed(realm, constructor, kWellKnownNames[i], jsCellValue(heap->wellKnown[i]), 0);
    jsDefineNamed(realm, constructor, "for", jsCellValue(jsNativeCreate(realm, "for", 1, symbolFor)),
        JsPropertyFlag_Hidden);
    jsDefineNamed(realm, constructor, "keyFor", jsCellValue(jsNativeCreate(realm, "keyFor", 1, symbolKeyFor)),
        JsPropertyFlag_Hidden);
    jsDefineNamed(realm, prototype, "toString", jsCellValue(jsNativeCreate(realm, "toString", 0, symbolToString)),
        JsPropertyFlag_Hidden);
    jsDefineNamed(realm, prototype, "valueOf", jsCellValue(jsNativeCreate(realm, "valueOf", 0, symbolValueOf)),
        JsPropertyFlag_Hidden);
    JsAccessor* description = static_cast<JsAccessor*>(jsAllocate(heap, JsCellKind_Accessor, sizeof(JsAccessor)));
    description->getter = jsCellValue(jsNativeCreate(realm, "get description", 0, symbolDescription));
    jsDefineNamed(realm, prototype, "description", jsCellValue(description),
        JsPropertyFlag_Configurable | JsPropertyFlag_Accessor);
    jsDefineOwn(heap, prototype, jsWellKnownKey(heap, JsWellKnown_ToPrimitive),
        jsCellValue(jsNativeCreate(realm, "[Symbol.toPrimitive]", 1, symbolValueOf)), JsPropertyFlag_Configurable);
    jsDefineOwn(heap, prototype, jsWellKnownKey(heap, JsWellKnown_ToStringTag),
        jsCellValue(jsStringFromText(heap, "Symbol")), JsPropertyFlag_Configurable);
}

} // namespace pr_impl
