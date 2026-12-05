// Web IDL's conversions and exceptions for lib/js's toolkit (webidl_js_binding.h).
//
// webidl - https://webidl.spec.whatwg.org/

#include "pr/webidl_js_binding.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/float.h"
#include "pr/utf8.h"
#include "pr/webidl.h"

namespace pr {

namespace {

// ConvertToInt's modulo of a number already truncated, into the range of `bits` bits. A signed result comes from the
// remainder, whose sign is the number's, without passing through the unsigned range, where 64 bits lose a negative
// number's low bits to rounding.
double wrapInteger(double number, uint32_t bits, bool isSigned) {
    // 2^bits, which a double holds exactly for every width, 64 among them.
    double range = bits >= 64 ? 18446744073709551616.0 : double(uint64_t(1) << bits);
    double modulo = prF64Fmod(number, range);
    if (isSigned) {
        if (modulo >= range / 2)
            modulo -= range;
        else if (modulo < -range / 2)
            modulo += range;
    } else if (modulo < 0) {
        modulo += range;
    }
    return modulo;
}

} // namespace

bool webIdlJsThrowStatus(PrJsCall* call, PrStatus status) {
    PrStringView name = {};
    switch (status) {
        case PrStatus_NotAllowed:
            name = "HierarchyRequestError";
            break;
        case PrStatus_NotFound:
            name = "NotFoundError";
            break;
        case PrStatus_InvalidData:
            name = "InvalidCharacterError";
            break;
        case PrStatus_Syntax:
            name = "SyntaxError";
            break;
        case PrStatus_OutOfRange:
            name = "IndexSizeError";
            break;
        case PrStatus_InvalidState:
            name = "InvalidStateError";
            break;
        case PrStatus_NotSupported:
            name = "NotSupportedError";
            break;
        case PrStatus_WrongType:
            name = "InvalidNodeTypeError";
            break;
        case PrStatus_Foreign:
            name = "WrongDocumentError";
            break;
        case PrStatus_ReadOnly:
            name = "NoModificationAllowedError";
            break;
        case PrStatus_Limit:
            // A result past what the engine holds, as a string that script makes too long is.
            return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_RangeError, "the result is too large");
        default:
            // A status that names no DOMException of its own is an operation's failure for its own reason.
            name = "OperationError";
            break;
    }
    return prWebIdlJsThrow(prJsCallRealm(call), name, "");
}

bool webIdlJsToBoolean(PrJsRealm* realm, PrJsValue value, bool* out) {
    (void)realm;
    *out = prJsValueToBoolean(value);
    return true;
}

bool webIdlJsToInteger(PrJsRealm* realm, PrJsValue value, uint32_t bits, bool isSigned, double* out) {
    double number = 0;
    if (!prJsValueToNumber(realm, value, &number))
        return false;
    *out = prF64IsFinite(number) ? wrapInteger(prF64Trunc(number), bits, isSigned) : 0;
    if (*out == 0)
        *out = 0;
    return true;
}

bool webIdlJsToDouble(PrJsRealm* realm, PrJsValue value, bool restricted, double* out) {
    if (!prJsValueToNumber(realm, value, out))
        return false;
    if (restricted && !prF64IsFinite(*out))
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "the value is not a finite number");
    return true;
}

bool webIdlJsToString(PrJsRealm* realm, PrJsValue value, bool usv, PrStringView* out, PrRawString* scalars) {
    *scalars = prRawStringNull();
    if (!prJsValueToString(realm, value, out))
        return false;
    if (!usv || prUtf8Validate(*out) == out->size)
        return true;
    // A USVString has a replacement character for each lone surrogate (webidl/#es-USVString).
    *scalars = prRawStringEmpty();
    for (size_t at = 0; at < out->size;) {
        uint32_t codePoint = 0;
        at += prWtf8DecodeScalar(*out, at, &codePoint);
        char encoded[kPrUtf8MaxBytes];
        prRawStringAppend(scalars, {encoded, prUtf8Encode(codePoint, encoded)});
    }
    *out = prRawStringView(scalars);
    return true;
}

bool webIdlJsToUsvString(PrJsRealm* realm, PrJsValue value, PrStringView* out) {
    PrRawString scalars = prRawStringNull();
    if (!webIdlJsToString(realm, value, true, out, &scalars))
        return false;
    if (prRawStringIsNull(&scalars))
        return true;
    PrJsValue converted = prJsString(prJsRealmHeap(realm), prRawStringView(&scalars));
    prRawStringReset(&scalars);
    return prJsValueToString(realm, converted, out);
}

bool webIdlJsToByteString(PrJsRealm* realm, PrJsValue value, PrStringView* out, PrRawString* bytes) {
    *bytes = prRawStringNull();
    if (!prJsValueToString(realm, value, out))
        return false;
    bool ascii = true;
    for (size_t i = 0; i < out->size && ascii; ++i)
        ascii = uint8_t(out->data[i]) < 0x80;
    if (ascii)
        return true;
    *bytes = prRawStringEmpty();
    for (size_t at = 0; at < out->size;) {
        uint32_t codePoint = 0;
        at += prWtf8Decode(*out, at, &codePoint);
        if (codePoint > 0xff) {
            prRawStringReset(bytes);
            return prJsThrowError(realm, PrJsErrorKind_TypeError, "the string has a character above U+00FF");
        }
        char byte = char(codePoint);
        prRawStringAppend(bytes, {&byte, 1});
    }
    *out = prRawStringView(bytes);
    return true;
}

bool webIdlJsUnionBufferSource(PrJsRealm* realm, PrJsValue value, PrByteView* out, bool* buffer) {
    *buffer = prJsValueBytes(value, false, out);
    if (*buffer || !prJsValueBytes(value, true, out))
        return true;
    *out = {};
    return prJsThrowError(realm, PrJsErrorKind_TypeError, "a shared buffer is not a BufferSource");
}

bool webIdlJsUnionSequence(PrJsRealm* realm, PrJsValue value, bool (*item)(void* PR_NULLABLE context, PrJsValue value),
        void* PR_NULLABLE context, bool* sequence) {
    *sequence = false;
    if (prJsValueObject(value) == nullptr)
        return true;
    PrJsValue method = prJsUndefined();
    if (!prJsValueMethod(realm, value, PrJsWellKnownSymbol_Iterator, &method))
        return false;
    if (prJsValueIsUndefined(method))
        return true;
    *sequence = true;
    return prJsValueIterate(realm, value, method, item, context);
}

PrJsObject* webIdlJsWaitForAll(PrJsRealm* realm, PrJsObject* PR_NONNULL const* PR_NULLABLE promises, uint32_t count) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    PrJsObject* result = prJsObjectCreatePromise(realm);
    if (count == 0) {
        prJsPromiseResolve(realm, result, prJsObjectValue(prJsObjectCreateArray(realm)));
        return result;
    }
    // The wait's state, which each reaction holds with the index of its promise: the promise, the values so far, and
    // the number of promises yet to fulfill.
    PrJsObject* state = prJsObjectCreate(heap);
    PrJsObject* values = prJsObjectCreateArray(realm);
    for (uint32_t i = 0; i < count; ++i)
        prJsArrayPush(values, prJsUndefined());
    prJsObjectDefine(heap, state, "promise", prJsObjectValue(result), PrJsAttribute_All);
    prJsObjectDefine(heap, state, "values", prJsObjectValue(values), PrJsAttribute_All);
    prJsObjectDefine(heap, state, "remaining", prJsNumber(count), PrJsAttribute_All);
    auto fulfilled = [](void* PR_NULLABLE, PrJsCall* call) {
        PrJsRealm* current = prJsCallRealm(call);
        PrJsHeap* at = prJsRealmHeap(current);
        PrJsObject* held = prJsValueObject(prJsCallHeld(call));
        PrJsObject* wait = prJsValueObject(prJsObjectOwnProperty(at, held, "state"));
        uint32_t index = uint32_t(prJsValueNumber(prJsObjectOwnProperty(at, held, "index")));
        PrJsObject* gathered = prJsValueObject(prJsObjectOwnProperty(at, wait, "values"));
        prJsObjectDefineIndex(at, gathered, index, prJsCallArg(call, 0), PrJsAttribute_All);
        uint32_t remaining = uint32_t(prJsValueNumber(prJsObjectOwnProperty(at, wait, "remaining"))) - 1;
        prJsObjectDefine(at, wait, "remaining", prJsNumber(remaining), PrJsAttribute_All);
        if (remaining != 0)
            return true;
        return prJsPromiseResolve(current, prJsValueObject(prJsObjectOwnProperty(at, wait, "promise")),
            prJsObjectValue(gathered));
    };
    auto rejected = [](void* PR_NULLABLE, PrJsCall* call) {
        PrJsHeap* at = prJsRealmHeap(prJsCallRealm(call));
        PrJsObject* wait = prJsValueObject(prJsObjectOwnProperty(at, prJsValueObject(prJsCallHeld(call)), "state"));
        prJsPromiseReject(prJsCallRealm(call), prJsValueObject(prJsObjectOwnProperty(at, wait, "promise")),
            prJsCallArg(call, 0));
        return true;
    };
    for (uint32_t i = 0; i < count; ++i) {
        PrJsObject* held = prJsObjectCreate(heap);
        prJsObjectDefine(heap, held, "state", prJsObjectValue(state), PrJsAttribute_All);
        prJsObjectDefine(heap, held, "index", prJsNumber(i), PrJsAttribute_All);
        PrJsValue holding = prJsObjectValue(held);
        PrJsObject* onFulfilled = prJsObjectCreateFunctionHolding(realm, "", 1, fulfilled, nullptr, holding);
        PrJsObject* onRejected = prJsObjectCreateFunctionHolding(realm, "", 1, rejected, nullptr, holding);
        prJsPromiseThen(realm, promises[i], prJsObjectValue(onFulfilled), prJsObjectValue(onRejected));
    }
    return result;
}

PrJsValue webIdlJsByteString(PrJsRealm* realm, PrStringView bytes) {
    bool ascii = true;
    for (size_t i = 0; i < bytes.size && ascii; ++i)
        ascii = uint8_t(bytes.data[i]) < 0x80;
    PrJsHeap* heap = prJsRealmHeap(realm);
    if (ascii)
        return prJsString(heap, bytes);
    PrRawString text = prRawStringEmpty();
    for (size_t i = 0; i < bytes.size; ++i) {
        char encoded[kPrUtf8MaxBytes];
        prRawStringAppend(&text, {encoded, prUtf8Encode(uint8_t(bytes.data[i]), encoded)});
    }
    PrJsValue string = prJsString(heap, prRawStringView(&text));
    prRawStringReset(&text);
    return string;
}

} // namespace pr
