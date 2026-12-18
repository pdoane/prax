// Headers, Request and Response in lib/js (pr/fetch_js.h). Each wrapper's handle is lib/fetch's object, which holds the
// object's state and does its steps; the binding converts script's values. A Request's and a Response's Headers is the
// same object each time ([SameObject]), which its wrapper keeps, as it keeps the signal that the object follows.
//
// fetch - https://fetch.spec.whatwg.org/#fetch-api

#include "pr/fetch_js.h"

#include "pr/alloc.h"
#include "pr/count_of.h"
#include "pr/dom_abort.h"
#include "pr/fetch_blob_js.h"
#include "pr/js_binding.h"
#include "pr/js_class.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/url.h"
#include "pr/url_js.h"
#include "pr/webidl_js.h"
#include "pr/webidl_js_binding.h"

#include "fetch/js/src/fetch_blob_js.h"

PR_ASSUME_NONNULL_BEGIN

struct PrFetchJs {
    PrFetchJsDesc desc;
    PrJsRealm* realm;
};

namespace pr_impl {

using namespace pr;

namespace {

// The internal values of a Request's and a Response's wrapper: its Headers, and the signal that it follows.
constexpr uint32_t kInternalHeaders = 0;
constexpr uint32_t kInternalSignal = 1;

PrFetchJs* bindingOf(void* PR_NULLABLE context) {
    return static_cast<PrFetchJs*>(context);
}

PrJsValue text(PrJsRealm* realm, PrStringView value) {
    return prJsString(prJsRealmHeap(realm), value);
}

bool typeError(PrJsRealm* realm, PrStringView message) {
    return prJsThrowError(realm, PrJsErrorKind_TypeError, message);
}

// Throws the TypeError that a status of a Headers operation stands for, or returns true for Ok.
bool headersStatus(PrJsRealm* realm, PrStatus status) {
    switch (status) {
        case PrStatus_Ok: return true;
        case PrStatus_ReadOnly: return typeError(realm, "Headers are immutable");
        default: return typeError(realm, "Invalid header name or value");
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Headers (fetch/#headers-class)

PrFetchHeaders* headersOf(void* handle) {
    return static_cast<PrFetchHeaders*>(handle);
}

void headersRetain(void* handle) {
    prFetchHeadersRetain(headersOf(handle));
}

void headersRelease(void* handle) {
    prFetchHeadersRelease(headersOf(handle));
}

// The pairs that Headers iterates: the sorted and combined list.
bool headersPair(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* key, PrJsValue* value) {
    uint32_t count = 0;
    const PrFetchHeader* sorted = prFetchHeadersSorted(headersOf(handle), &count);
    if (index >= count)
        return false;
    *key = webIdlJsByteString(realm, sorted[index].name);
    *value = webIdlJsByteString(realm, sorted[index].value);
    return true;
}

constexpr PrJsHostClass kHeadersClass = {
    .name = "Headers",
    .retainFn = headersRetain,
    .releaseFn = headersRelease,
    .pairFn = headersPair,
};

PrJsValue wrapHeaders(PrJsRealm* realm, PrFetchHeaders* headers) {
    return prJsObjectValue(prJsWrap(realm, &kHeadersClass, headers));
}

// The pairs of a HeadersInit, converted before any is appended (fetch/#concept-headers-fill), and whether a pair of the
// sequence form did not have exactly a name and a value, which the fill throws for once all are converted.
struct HeaderPairs {
    PrJsRealm* realm;
    RawArray<PrRawString> parts;    // names and values, alternately
    bool given;                     // false for a HeadersInit that is not there
    bool badPair;

    void push(PrStringView part) {
        parts.push(prRawStringCopy(part));
    }
    void reset() {
        for (uint32_t i = 0; i < parts.count; ++i)
            prRawStringReset(&parts.data[i]);
        parts.reset();
    }
};

// A pair of the sequence: a sequence of exactly a name and a value.
bool readPair(void* PR_NULLABLE context, PrJsValue item) {
    HeaderPairs* pairs = static_cast<HeaderPairs*>(context);
    struct Pair {
        HeaderPairs* pairs;
        uint32_t count;
    } pair = {.pairs = pairs, .count = 0};
    auto part = [](void* PR_NULLABLE partContext, PrJsValue value) {
        Pair* at = static_cast<Pair*>(partContext);
        WebIdlJsByteString string = {};
        bool ok = string.read(at->pairs->realm, value);
        if (ok && at->count < 2)
            at->pairs->push(string.view);
        string.reset();
        ++at->count;
        return ok;
    };
    uint32_t before = pairs->parts.count;
    if (!prJsValueSequence(pairs->realm, item, part, &pair))
        return false;
    if (pair.count == 2)
        return true;
    while (pairs->parts.count > before)
        prRawStringReset(&pairs->parts.data[--pairs->parts.count]);
    pairs->badPair = true;
    return true;
}

// A record<ByteString, ByteString>'s key or value (webidl/#es-record), which the pairs take in turn.
bool readRecordPart(void* PR_NULLABLE context, PrJsValue part) {
    HeaderPairs* pairs = static_cast<HeaderPairs*>(context);
    WebIdlJsByteString string = {};
    bool ok = string.read(pairs->realm, part);
    if (ok)
        pairs->push(string.view);
    string.reset();
    return ok;
}

// Converts a HeadersInit (fetch/#typedefdef-headersinit), a sequence of pairs or a record, into `pairs`.
bool readHeadersInit(PrJsRealm* realm, PrJsValue init, HeaderPairs* pairs) {
    *pairs = {.realm = realm, .parts = {}, .given = true, .badPair = false};
    if (prJsValueObject(init) == nullptr)
        return typeError(realm, "HeadersInit must be an object");
    PrJsValue method = prJsUndefined();
    if (!prJsValueMethod(realm, init, PrJsWellKnownSymbol_Iterator, &method))
        return false;
    if (!prJsValueIsUndefined(method))
        return prJsValueIterate(realm, init, method, readPair, pairs);
    return prJsValueRecord(realm, init, readRecordPart, readRecordPart, pairs);
}

// Fills `headers` with the converted pairs (fetch/#concept-headers-fill), which throws for a pair that is not one, and
// for a name or a value that is not one.
bool fillHeaders(PrJsRealm* realm, const HeaderPairs& pairs, PrFetchHeaders* headers) {
    if (pairs.badPair)
        return typeError(realm, "A header must be a pair of a name and a value");
    bool ok = true;
    for (uint32_t i = 0; ok && i < pairs.parts.count; i += 2) {
        ok = headersStatus(realm, prFetchHeadersAppend(headers, prRawStringView(&pairs.parts.data[i]),
            prRawStringView(&pairs.parts.data[i + 1])));
    }
    return ok;
}

// Headers(init) (fetch/#dom-headers).
bool headersConstruct(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "Headers must be called with new");
    PrFetchHeaders* headers = prFetchHeadersCreate(PrFetchHeadersGuard_None);
    PrJsValue init = prJsCallArg(call, 0);
    HeaderPairs pairs = {};
    bool ok = prJsValueIsUndefined(init) || (readHeadersInit(realm, init, &pairs) && fillHeaders(realm, pairs, headers));
    pairs.reset();
    if (ok)
        prJsCallReturn(call, wrapHeaders(realm, headers));
    prFetchHeadersRelease(headers);
    return ok;
}

PrFetchHeaders* PR_NULLABLE thisHeaders(PrJsCall* call) {
    return static_cast<PrFetchHeaders*>(prJsCallThisHandle(call, &kHeadersClass));
}

// append(name, value) and set(name, value).
template <PrStatus (*Change)(PrFetchHeaders*, PrStringView, PrStringView)>
bool headersChange(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrFetchHeaders* headers = thisHeaders(call);
    WebIdlJsByteString name = {};
    WebIdlJsByteString value = {};
    bool ok = headers != nullptr && name.read(realm, prJsCallArg(call, 0)) && value.read(realm, prJsCallArg(call, 1)) &&
        headersStatus(realm, Change(headers, name.view, value.view));
    name.reset();
    value.reset();
    return ok;
}

bool headersDelete(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrFetchHeaders* headers = thisHeaders(call);
    WebIdlJsByteString name = {};
    bool ok = headers != nullptr && name.read(realm, prJsCallArg(call, 0)) &&
        headersStatus(realm, prFetchHeadersDelete(headers, name.view));
    name.reset();
    return ok;
}

bool headersGet(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrFetchHeaders* headers = thisHeaders(call);
    WebIdlJsByteString name = {};
    PrRawString value = prRawStringNull();
    bool ok = headers != nullptr && name.read(realm, prJsCallArg(call, 0)) &&
        headersStatus(realm, prFetchHeadersValue(headers, name.view, &value));
    if (ok)
        prJsCallReturn(call,
            prRawStringIsNull(&value) ? prJsNull() : webIdlJsByteString(realm, prRawStringView(&value)));
    prRawStringReset(&value);
    name.reset();
    return ok;
}

bool headersHas(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrFetchHeaders* headers = thisHeaders(call);
    WebIdlJsByteString name = {};
    bool has = false;
    bool ok = headers != nullptr && name.read(realm, prJsCallArg(call, 0)) &&
        headersStatus(realm, prFetchHeadersHas(headers, name.view, &has));
    name.reset();
    return ok && prJsCallReturn(call, prJsBool(has));
}

bool headersGetSetCookie(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrFetchHeaders* headers = thisHeaders(call);
    if (headers == nullptr)
        return false;
    PrJsObject* array = prJsObjectCreateArray(realm);
    for (uint32_t i = 0; i < prFetchHeadersSetCookieCount(headers); ++i)
        prJsArrayPush(array, webIdlJsByteString(realm, prFetchHeadersSetCookie(headers, i)));
    return prJsCallReturn(call, prJsObjectValue(array));
}

constexpr PrJsMember kHeadersMembers[] = {
    jsOperation("append", 2, headersChange<prFetchHeadersAppend>),
    jsOperation("delete", 1, headersDelete),
    jsOperation("get", 1, headersGet),
    jsOperation("getSetCookie", 0, headersGetSetCookie),
    jsOperation("has", 1, headersHas),
    jsOperation("set", 2, headersChange<prFetchHeadersSet>),
};

// ---------------------------------------------------------------------------------------------------------------------
// Bodies (fetch/#body-mixin)

enum {
    Reading_ArrayBuffer,
    Reading_Blob,
    Reading_Bytes,
    Reading_Json,
    Reading_Text,
};
typedef uint8_t Reading;

// Consumes a body (fetch/#concept-body-consume-body) into a promise of the current realm, which settles at once, since
// the body's bytes are all here, with them as `How` packages them (fetch/#concept-body-package-data) in `relevant`, the
// body's object's relevant realm. A body that was used rejects with a TypeError, and then one that `signal`'s abort
// errored with its reason.
template <Reading How>
PrJsValue consume(PrFetchJs* binding, PrJsRealm* relevant, PrFetchBody* body, PrFetchHeaders* headers, PrJsValue signal) {
    PrJsRealm* current = binding->realm;
    PrJsHeap* heap = prJsRealmHeap(current);
    PrJsObject* promise = prJsObjectCreatePromise(current);
    if (prFetchBodyIsUsed(body)) {
        typeError(current, "The body has already been read");
        prJsPromiseReject(current, promise, prJsExceptionTake(heap));
        return prJsObjectValue(promise);
    }
    PrDomAbortSignal* aborted = prDomJsAbortSignalFromValue(signal);
    if (aborted != nullptr && prDomAbortSignalAborted(aborted) && !prFetchBodyIsNull(body)) {
        prJsPromiseReject(current, promise, prDomJsAbortSignalReason(binding->desc.dom, aborted));
        return prJsObjectValue(promise);
    }
    PrJsRealm* realm = relevant;
    PrByteView bytes = {};
    if (prFetchBodyConsume(body, &bytes) != PrStatus_Ok) {
        typeError(current, "The body has already been read");
        prJsPromiseReject(current, promise, prJsExceptionTake(heap));
        return prJsObjectValue(promise);
    }
    PrJsValue value = prJsUndefined();
    bool ok = true;
    if (How == Reading_ArrayBuffer) {
        value = prJsObjectValue(prJsObjectCreateArrayBuffer(realm, bytes));
    } else if (How == Reading_Bytes) {
        value = prJsObjectValue(prJsObjectCreateTypedArray(realm, PrJsTypedArrayType_Uint8, bytes));
    } else if (How == Reading_Blob) {
        // The body's MIME type (fetch/#concept-body-mime-type), serialized, or the empty string if its headers give
        // none.
        PrRawString values = prRawStringNull();
        prFetchHeadersValue(headers, "content-type", &values);
        PrMimeType* type = nullptr;
        PrRawString serialized = prRawStringNull();
        if (!prRawStringIsNull(&values) && prFetchExtractMimeType(prRawStringView(&values), &type))
            serialized = prMimeTypeSerialize(type);
        prMimeTypeDestroy(type);
        PrStringView mime = prRawStringView(&serialized);
        value = prJsObjectValue(prFetchJsBlob(realm, prFetchBlobCreate(bytes, mime.data != nullptr ? mime : "")));
        prRawStringReset(&serialized);
        prRawStringReset(&values);
    } else {
        // UTF-8 decode (encoding/#utf-8-decode): without a byte order mark, and U+FFFD for each ill-formed subpart.
        PrStringView view = prStringFromBytes(bytes);
        if (prStringStartsWith(view, "\xEF\xBB\xBF"))
            view = {view.data + 3, view.size - 3};
        PrTextBuffer decoded = {};
        prTextBufferAppendUtf8(&decoded, view);
        if (How == Reading_Json)
            ok = prJsJsonParse(realm, prTextBufferView(&decoded), &value);
        else
            value = text(realm, prTextBufferView(&decoded));
        prTextBufferReset(&decoded);
    }
    if (ok)
        prJsPromiseResolve(current, promise, value);
    else
        prJsPromiseReject(current, promise, prJsExceptionTake(heap));
    return prJsObjectValue(promise);
}

// ---------------------------------------------------------------------------------------------------------------------
// Request (fetch/#request-class)

PrFetchRequest* requestOf(void* handle) {
    return static_cast<PrFetchRequest*>(handle);
}

void requestRetain(void* handle) {
    prFetchRequestRetain(requestOf(handle));
}

void requestRelease(void* handle) {
    prFetchRequestRelease(requestOf(handle));
}

constexpr PrJsHostClass kRequestClass = {.name = "Request", .retainFn = requestRetain, .releaseFn = requestRelease};

// The wrapper of a request, with its Headers and its signal, which takes the caller's reference to the request.
PrJsObject* wrapRequest(PrJsRealm* realm, PrFetchRequest* request, PrJsValue signal) {
    PrJsObject* wrapper = prJsWrap(realm, &kRequestClass, request);
    prFetchRequestRelease(request);
    prJsWrapperSetInternal(wrapper, kInternalHeaders, wrapHeaders(realm, prFetchRequestHeaders(request)));
    prJsWrapperSetInternal(wrapper, kInternalSignal, signal);
    return wrapper;
}

// An enumeration member of a RequestInit (webidl/#es-enumeration), which `FromName` reads, or a TypeError.
template <typename T, bool (*FromName)(PrStringView, T*)>
bool readEnum(PrJsRealm* realm, PrJsValue init, PrStringView name, bool* has, T* out) {
    PrJsValue value = prJsUndefined();
    if (!prJsValueProperty(realm, init, name, &value))
        return false;
    *has = !prJsValueIsUndefined(value);
    if (!*has)
        return true;
    PrStringView given = {};
    if (!prJsValueToString(realm, value, &given))
        return false;
    return FromName(given, out) || typeError(realm, "A member of RequestInit names no value of its enumeration");
}

// The values of a RequestInit's enumerations that lib/fetch does not keep: duplex and priority.
bool duplexFromName(PrStringView name, uint8_t* out) {
    *out = 0;
    return name == "half";
}

bool priorityFromName(PrStringView name, uint8_t* out) {
    *out = 0;
    return name == "high" || name == "low" || name == "auto";
}

// A RequestInit (fetch/#requestinit) as its members are read, in the order of their names, which holds what they
// convert to.
struct RequestInit {
    PrFetchRequestInit init;
    PrFetchJsBody body;
    HeaderPairs headerPairs;            // the converted headers, which the request's steps fill its headers with
    PrFetchHeaders* PR_NULLABLE headers;
    WebIdlJsByteString method;
    PrJsValue signal;                   // an AbortSignal, or undefined for none

    void reset() {
        prFetchJsBodyReset(&body);
        headerPairs.reset();
        prFetchHeadersRelease(headers);
        method.reset();
    }
};

bool readRequestInit(PrJsRealm* realm, PrJsValue dictionary, RequestInit* out) {
    *out = {.init = {}, .body = {}, .headerPairs = {}, .headers = nullptr, .method = {}, .signal = prJsUndefined()};
    if (prJsValueIsUndefined(dictionary) || prJsValueIsNull(dictionary))
        return true;
    if (prJsValueObject(dictionary) == nullptr)
        return typeError(realm, "RequestInit must be a dictionary");
    PrFetchRequestInit& init = out->init;
    PrJsValue value = prJsUndefined();
    if (!prJsValueProperty(realm, dictionary, "body", &value))
        return false;
    init.hasBody = !prJsValueIsUndefined(value) && !prJsValueIsNull(value);
    if (init.hasBody) {
        if (!prFetchJsBodyRead(realm, value, &out->body))
            return false;
        init.body = out->body.init;
    }
    bool has = false;
    uint8_t ignored = 0;
    if (!readEnum<PrFetchCache, prFetchCacheFromName>(realm, dictionary, "cache", &init.hasCache, &init.cache) ||
            !readEnum<PrFetchCredentials, prFetchCredentialsFromName>(realm, dictionary, "credentials",
                &init.hasCredentials, &init.credentials) ||
            !readEnum<uint8_t, duplexFromName>(realm, dictionary, "duplex", &has, &ignored))
        return false;
    if (!prJsValueProperty(realm, dictionary, "headers", &value))
        return false;
    if (!prJsValueIsUndefined(value) && !readHeadersInit(realm, value, &out->headerPairs))
        return false;
    if (!prJsValueProperty(realm, dictionary, "integrity", &value))
        return false;
    init.hasIntegrity = !prJsValueIsUndefined(value);
    if (init.hasIntegrity && !prJsValueToString(realm, value, &init.integrity))
        return false;
    if (!prJsValueProperty(realm, dictionary, "keepalive", &value))
        return false;
    init.hasKeepalive = !prJsValueIsUndefined(value);
    init.keepalive = prJsValueToBoolean(value);
    if (!prJsValueProperty(realm, dictionary, "method", &value))
        return false;
    init.hasMethod = !prJsValueIsUndefined(value);
    if (init.hasMethod) {
        if (!out->method.read(realm, value))
            return false;
        init.method = out->method.view;
    }
    if (!readEnum<PrFetchMode, prFetchModeFromName>(realm, dictionary, "mode", &init.hasMode, &init.mode) ||
            !readEnum<uint8_t, priorityFromName>(realm, dictionary, "priority", &has, &ignored) ||
            !readEnum<PrFetchRedirect, prFetchRedirectFromName>(realm, dictionary, "redirect", &init.hasRedirect,
                &init.redirect))
        return false;
    if (!prJsValueProperty(realm, dictionary, "referrer", &value))
        return false;
    init.hasReferrer = !prJsValueIsUndefined(value);
    if (init.hasReferrer && !webIdlJsToUsvString(realm, value, &init.referrer))
        return false;
    if (!readEnum<PrFetchReferrerPolicy, prFetchReferrerPolicyFromName>(realm, dictionary, "referrerPolicy",
            &init.hasReferrerPolicy, &init.referrerPolicy))
        return false;
    if (!prJsValueProperty(realm, dictionary, "signal", &value))
        return false;
    if (!prJsValueIsUndefined(value) && !prJsValueIsNull(value)) {
        if (prDomJsAbortSignalFromValue(value) == nullptr)
            return typeError(realm, "A request's signal must be an AbortSignal");
        out->signal = value;
    }
    if (!prJsValueProperty(realm, dictionary, "window", &value))
        return false;
    init.hasWindow = !prJsValueIsUndefined(value) && !prJsValueIsNull(value);
    return true;
}

// new Request(input, init)'s steps (fetch/#dom-request): writes the request and the wrapper of the signal that it
// follows, its init's, or else its input's, which a new signal follows.
bool makeRequest(PrFetchJs* binding, PrJsValue input, PrJsValue initValue, PrFetchRequest** out, PrJsValue* signal) {
    PrJsRealm* realm = binding->realm;
    *out = nullptr;
    PrFetchRequest* source = static_cast<PrFetchRequest*>(prJsValueHandle(input, &kRequestClass));
    PrStringView url = {};
    if (source == nullptr && !webIdlJsToUsvString(realm, input, &url))
        return false;
    RequestInit init = {};
    bool ok = readRequestInit(realm, initValue, &init);
    // The init's headers fill the request's once the init is converted.
    if (ok && init.headerPairs.given) {
        init.headers = prFetchHeadersCreate(PrFetchHeadersGuard_None);
        init.init.headers = init.headers;
        ok = fillHeaders(realm, init.headerPairs, init.headers);
    }
    if (ok) {
        PrRawString base = prRawStringNull();
        if (binding->desc.baseUrl != nullptr)
            base = binding->desc.baseUrl(binding->desc.context);
        PrStringView error = {};
        ok = prFetchRequestCreate(source, url, prRawStringView(&base), &init.init, out, &error) == PrStatus_Ok ||
            typeError(realm, error);
        prRawStringReset(&base);
    }
    if (ok) {
        PrJsValue followed = init.signal;
        if (prJsValueIsUndefined(followed) && source != nullptr)
            followed = prJsWrapperInternal(prJsValueObject(input), kInternalSignal);
        PrDomAbortSignal* given = prDomJsAbortSignalFromValue(followed);
        *signal = prJsObjectValue(prDomJsAbortSignalAny(binding->desc.dom, given != nullptr ? &given : nullptr,
            given != nullptr ? 1 : 0));
    }
    init.reset();
    return ok;
}

bool requestConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrFetchJs* binding = bindingOf(context);
    if (!prJsCallIsConstruct(call))
        return typeError(prJsCallRealm(call), "Request must be called with new");
    PrFetchRequest* request = nullptr;
    PrJsValue signal = prJsUndefined();
    if (!makeRequest(binding, prJsCallArg(call, 0), prJsCallArg(call, 1), &request, &signal))
        return false;
    return prJsCallReturn(call, prJsObjectValue(wrapRequest(binding->realm, request, signal)));
}

PrFetchRequest* PR_NULLABLE thisRequest(PrJsCall* call) {
    return static_cast<PrFetchRequest*>(prJsCallThisHandle(call, &kRequestClass));
}

template <PrStringView (*Get)(const PrFetchRequest*)>
bool requestString(void* PR_NULLABLE, PrJsCall* call) {
    PrFetchRequest* request = thisRequest(call);
    return request != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), Get(request)));
}

// A member that is an enumeration's value, which `Name` names.
template <typename T, T (*Get)(const PrFetchRequest*), PrStringView (*Name)(T)>
bool requestName(void* PR_NULLABLE, PrJsCall* call) {
    PrFetchRequest* request = thisRequest(call);
    return request != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), Name(Get(request))));
}

bool requestMethod(void* PR_NULLABLE, PrJsCall* call) {
    PrFetchRequest* request = thisRequest(call);
    return request != nullptr &&
        prJsCallReturn(call, webIdlJsByteString(prJsCallRealm(call), prFetchRequestMethod(request)));
}

// A member that a request of script always has the same value of: destination, which is for no element, and duplex.
template <JsName Value>
bool requestFixed(void* PR_NULLABLE, PrJsCall* call) {
    return thisRequest(call) != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), Value.view()));
}

bool requestKeepalive(void* PR_NULLABLE, PrJsCall* call) {
    PrFetchRequest* request = thisRequest(call);
    return request != nullptr && prJsCallReturn(call, prJsBool(prFetchRequestKeepalive(request)));
}

// isReloadNavigation and isHistoryNavigation, which only a navigation's request sets.
bool requestFalse(void* PR_NULLABLE, PrJsCall* call) {
    return thisRequest(call) != nullptr && prJsCallReturn(call, prJsBool(false));
}

template <uint32_t Internal>
bool requestInternal(void* PR_NULLABLE, PrJsCall* call) {
    if (thisRequest(call) == nullptr)
        return false;
    return prJsCallReturn(call, prJsWrapperInternal(prJsCallThisWrapper(call), Internal));
}

bool requestBodyUsed(void* PR_NULLABLE, PrJsCall* call) {
    PrFetchRequest* request = thisRequest(call);
    return request != nullptr && prJsCallReturn(call, prJsBool(prFetchBodyIsUsed(prFetchRequestBody(request))));
}

// A promise that rejects with the pending exception, as a promise-returning operation's exceptions do.
bool rejected(PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsObject* promise = prJsObjectCreatePromise(realm);
    prJsPromiseReject(realm, promise, prJsExceptionTake(prJsRealmHeap(realm)));
    return prJsCallReturn(call, prJsObjectValue(promise));
}

template <Reading How>
bool requestRead(void* PR_NULLABLE context, PrJsCall* call) {
    PrFetchRequest* request = thisRequest(call);
    if (request == nullptr)
        return rejected(call);
    return prJsCallReturn(call,
        consume<How>(bindingOf(context), prJsWrapperRealm(prJsCallThisWrapper(call)), prFetchRequestBody(request),
            prFetchRequestHeaders(request), prJsUndefined()));
}

// clone() (fetch/#dom-request-clone), whose signal follows the request's.
bool requestClone(void* PR_NULLABLE context, PrJsCall* call) {
    PrFetchJs* binding = bindingOf(context);
    PrFetchRequest* request = thisRequest(call);
    if (request == nullptr)
        return false;
    PrFetchRequest* clone = nullptr;
    if (prFetchRequestClone(request, &clone) != PrStatus_Ok)
        return typeError(prJsCallRealm(call), "The body has already been read");
    // The clone and its dependent signal are of this's relevant realm.
    PrJsRealm* realm = prJsWrapperRealm(prJsCallThisWrapper(call));
    PrDomJs* dom = prDomJsFromRealm(realm);
    PrJsValue signal = prJsWrapperInternal(prJsCallThisWrapper(call), kInternalSignal);
    PrDomAbortSignal* followed = prDomJsAbortSignalFromValue(signal);
    PrJsValue cloneSignal = prJsObjectValue(prDomJsAbortSignalAny(dom != nullptr ? dom : binding->desc.dom, &followed, 1));
    return prJsCallReturn(call, prJsObjectValue(wrapRequest(realm, clone, cloneSignal)));
}

constexpr PrJsMember kRequestMembers[] = {
    jsAttribute("method", requestMethod),
    jsAttribute("url", requestString<prFetchRequestUrl>),
    jsAttribute("headers", requestInternal<kInternalHeaders>),
    jsAttribute("destination", requestFixed<"">),
    jsAttribute("referrer", requestString<prFetchRequestReferrer>),
    jsAttribute("referrerPolicy",
        requestName<PrFetchReferrerPolicy, prFetchRequestReferrerPolicy, prFetchReferrerPolicyName>),
    jsAttribute("mode", requestName<PrFetchMode, prFetchRequestMode, prFetchModeName>),
    jsAttribute("credentials", requestName<PrFetchCredentials, prFetchRequestCredentials, prFetchCredentialsName>),
    jsAttribute("cache", requestName<PrFetchCache, prFetchRequestCache, prFetchCacheName>),
    jsAttribute("redirect", requestName<PrFetchRedirect, prFetchRequestRedirect, prFetchRedirectName>),
    jsAttribute("integrity", requestString<prFetchRequestIntegrity>),
    jsAttribute("keepalive", requestKeepalive),
    jsAttribute("isReloadNavigation", requestFalse),
    jsAttribute("isHistoryNavigation", requestFalse),
    jsAttribute("signal", requestInternal<kInternalSignal>),
    jsAttribute("duplex", requestFixed<"half">),
    jsOperation("clone", 0, requestClone),
    jsAttribute("bodyUsed", requestBodyUsed),
    jsOperation("arrayBuffer", 0, requestRead<Reading_ArrayBuffer>),
    jsOperation("blob", 0, requestRead<Reading_Blob>),
    jsOperation("bytes", 0, requestRead<Reading_Bytes>),
    jsOperation("json", 0, requestRead<Reading_Json>),
    jsOperation("text", 0, requestRead<Reading_Text>),
};

// ---------------------------------------------------------------------------------------------------------------------
// Response (fetch/#response-class)

PrFetchResponse* responseOf(void* handle) {
    return static_cast<PrFetchResponse*>(handle);
}

void responseRetain(void* handle) {
    prFetchResponseRetain(responseOf(handle));
}

void responseRelease(void* handle) {
    prFetchResponseRelease(responseOf(handle));
}

constexpr PrJsHostClass kResponseClass = {.name = "Response", .retainFn = responseRetain, .releaseFn = responseRelease};

PrJsObject* wrapResponse(PrJsRealm* realm, PrFetchResponse* response, PrJsValue signal) {
    PrJsObject* wrapper = prJsWrap(realm, &kResponseClass, response);
    prFetchResponseRelease(response);
    prJsWrapperSetInternal(wrapper, kInternalHeaders, wrapHeaders(realm, prFetchResponseHeaders(response)));
    prJsWrapperSetInternal(wrapper, kInternalSignal, signal);
    return wrapper;
}

// A ResponseInit (fetch/#responseinit), whose members are read in the order of their names.
struct ResponseInit {
    PrFetchResponseInit init;
    HeaderPairs headerPairs;            // the converted headers, which making the response fills its headers with
    WebIdlJsByteString statusText;

    void reset() {
        prFetchHeadersRelease(init.headers);
        headerPairs.reset();
        statusText.reset();
    }
};

bool readResponseInit(PrJsRealm* realm, PrJsValue dictionary, ResponseInit* out) {
    *out = {.init = {}, .headerPairs = {}, .statusText = {}};
    if (prJsValueIsUndefined(dictionary) || prJsValueIsNull(dictionary))
        return true;
    if (prJsValueObject(dictionary) == nullptr)
        return typeError(realm, "ResponseInit must be a dictionary");
    PrJsValue value = prJsUndefined();
    if (!prJsValueProperty(realm, dictionary, "headers", &value))
        return false;
    if (!prJsValueIsUndefined(value) && !readHeadersInit(realm, value, &out->headerPairs))
        return false;
    if (!prJsValueProperty(realm, dictionary, "status", &value))
        return false;
    out->init.hasStatus = !prJsValueIsUndefined(value);
    double status = 0;
    if (out->init.hasStatus && !webIdlJsToInteger(realm, value, 16, false, &status))
        return false;
    out->init.status = uint16_t(status);
    if (!prJsValueProperty(realm, dictionary, "statusText", &value))
        return false;
    out->init.hasStatusText = !prJsValueIsUndefined(value);
    if (out->init.hasStatusText) {
        if (!out->statusText.read(realm, value))
            return false;
        out->init.statusText = out->statusText.view;
    }
    return true;
}

// Makes a response of `body` and `init`, throwing a RangeError or a TypeError as lib/fetch says.
bool makeResponse(PrJsRealm* realm, const PrFetchBodyInit* PR_NULLABLE body, ResponseInit& init, PrFetchResponse** out) {
    // The status and its text are checked first, and then the headers fill (fetch/#initialize-a-response).
    PrStringView checked = {};
    PrStatus status = prFetchResponseInitCheck(&init.init, &checked);
    if (status == PrStatus_OutOfRange)
        return prJsThrowError(realm, PrJsErrorKind_RangeError, checked);
    if (status != PrStatus_Ok)
        return typeError(realm, checked);
    if (init.headerPairs.given) {
        init.init.headers = prFetchHeadersCreate(PrFetchHeadersGuard_None);
        if (!fillHeaders(realm, init.headerPairs, init.init.headers))
            return false;
    }
    PrStringView error = {};
    status = prFetchResponseCreate(body, &init.init, out, &error);
    if (status == PrStatus_OutOfRange)
        return prJsThrowError(realm, PrJsErrorKind_RangeError, error);
    return status == PrStatus_Ok || typeError(realm, error);
}

// Response(body, init) (fetch/#dom-response).
bool responseConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrFetchJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "Response must be called with new");
    PrJsValue bodyValue = prJsCallArg(call, 0);
    bool hasBody = !prJsValueIsUndefined(bodyValue) && !prJsValueIsNull(bodyValue);
    PrFetchJsBody body = {};
    ResponseInit init = {};
    PrFetchResponse* response = nullptr;
    bool ok = (!hasBody || prFetchJsBodyRead(realm, bodyValue, &body)) && readResponseInit(realm, prJsCallArg(call, 1), &init) &&
        makeResponse(realm, hasBody ? &body.init : nullptr, init, &response);
    prFetchJsBodyReset(&body);
    init.reset();
    return ok && prJsCallReturn(call, prJsObjectValue(wrapResponse(binding->realm, response, prJsUndefined())));
}

// Response.error() (fetch/#dom-response-error).
bool responseError(void* PR_NULLABLE context, PrJsCall* call) {
    return prJsCallReturn(call,
        prJsObjectValue(wrapResponse(bindingOf(context)->realm, prFetchResponseCreateError(), prJsUndefined())));
}

// Response.redirect(url, status) (fetch/#dom-response-redirect): a response that redirects to the URL, which parses
// against the current settings' API base URL, with a redirect status, 302 by default.
bool responseRedirect(void* PR_NULLABLE context, PrJsCall* call) {
    PrFetchJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    PrStringView url = {};
    double status = 302;
    if (!webIdlJsToUsvString(realm, prJsCallArg(call, 0), &url))
        return false;
    if (!prJsValueIsUndefined(prJsCallArg(call, 1)) && !webIdlJsToInteger(realm, prJsCallArg(call, 1), 16, false, &status))
        return false;
    PrRawString base =
        binding->desc.baseUrl != nullptr ? binding->desc.baseUrl(binding->desc.context) : prRawStringNull();
    PrFetchResponse* response = nullptr;
    PrStringView error = {};
    PrStatus made = prFetchResponseCreateRedirect(url, prRawStringView(&base), uint16_t(status), &response, &error);
    prRawStringReset(&base);
    if (made == PrStatus_OutOfRange)
        return prJsThrowError(realm, PrJsErrorKind_RangeError, error);
    if (made != PrStatus_Ok)
        return typeError(realm, error);
    return prJsCallReturn(call, prJsObjectValue(wrapResponse(binding->realm, response, prJsUndefined())));
}

// Response.json(data, init) (fetch/#dom-response-json): data serialized as JSON.
bool responseJsonStatic(void* PR_NULLABLE context, PrJsCall* call) {
    PrFetchJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    // The init converts as an argument does, before the steps serialize the data.
    ResponseInit init = {};
    PrJsValue serialized = prJsUndefined();
    bool ok = readResponseInit(realm, prJsCallArg(call, 1), &init) &&
        prJsJsonStringify(realm, prJsCallArg(call, 0), &serialized);
    if (ok && prJsValueIsUndefined(serialized))
        ok = typeError(realm, "The value does not serialize as JSON");
    PrFetchResponse* response = nullptr;
    if (ok) {
        PrFetchBodyInit body = {.kind = PrFetchBodyKind_Json, .bytes = prStringBytes(prJsStringView(serialized))};
        ok = makeResponse(realm, &body, init, &response);
    }
    init.reset();
    return ok && prJsCallReturn(call, prJsObjectValue(wrapResponse(binding->realm, response, prJsUndefined())));
}

PrFetchResponse* PR_NULLABLE thisResponse(PrJsCall* call) {
    return static_cast<PrFetchResponse*>(prJsCallThisHandle(call, &kResponseClass));
}

template <PrStringView (*Get)(const PrFetchResponse*)>
bool responseString(void* PR_NULLABLE, PrJsCall* call) {
    PrFetchResponse* response = thisResponse(call);
    return response != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), Get(response)));
}

bool responseStatus(void* PR_NULLABLE, PrJsCall* call) {
    PrFetchResponse* response = thisResponse(call);
    return response != nullptr && prJsCallReturn(call, prJsNumber(prFetchResponseStatus(response)));
}

bool responseOk(void* PR_NULLABLE, PrJsCall* call) {
    PrFetchResponse* response = thisResponse(call);
    return response != nullptr && prJsCallReturn(call, prJsBool(prFetchIsOkStatus(prFetchResponseStatus(response))));
}

bool responseStatusText(void* PR_NULLABLE, PrJsCall* call) {
    PrFetchResponse* response = thisResponse(call);
    return response != nullptr &&
        prJsCallReturn(call, webIdlJsByteString(prJsCallRealm(call), prFetchResponseStatusText(response)));
}

// redirected (fetch/#dom-response-redirected), which the result of a fetch does not record.
bool responseRedirected(void* PR_NULLABLE, PrJsCall* call) {
    return thisResponse(call) != nullptr && prJsCallReturn(call, prJsBool(false));
}

bool responseHeaders(void* PR_NULLABLE, PrJsCall* call) {
    if (thisResponse(call) == nullptr)
        return false;
    return prJsCallReturn(call, prJsWrapperInternal(prJsCallThisWrapper(call), kInternalHeaders));
}

bool responseBodyUsed(void* PR_NULLABLE, PrJsCall* call) {
    PrFetchResponse* response = thisResponse(call);
    return response != nullptr && prJsCallReturn(call, prJsBool(prFetchBodyIsUsed(prFetchResponseBody(response))));
}

template <Reading How>
bool responseRead(void* PR_NULLABLE context, PrJsCall* call) {
    PrFetchResponse* response = thisResponse(call);
    if (response == nullptr)
        return rejected(call);
    PrJsValue signal = prJsWrapperInternal(prJsCallThisWrapper(call), kInternalSignal);
    return prJsCallReturn(call, consume<How>(bindingOf(context), prJsWrapperRealm(prJsCallThisWrapper(call)),
        prFetchResponseBody(response), prFetchResponseHeaders(response), signal));
}

// clone() (fetch/#dom-response-clone): its body is a branch of the same body, which the same abort errors.
bool responseClone(void* PR_NULLABLE, PrJsCall* call) {
    PrFetchResponse* response = thisResponse(call);
    if (response == nullptr)
        return false;
    PrFetchResponse* clone = nullptr;
    if (prFetchResponseClone(response, &clone) != PrStatus_Ok)
        return typeError(prJsCallRealm(call), "The body has already been read");
    PrJsValue signal = prJsWrapperInternal(prJsCallThisWrapper(call), kInternalSignal);
    // The clone is of this's relevant realm.
    PrJsRealm* realm = prJsWrapperRealm(prJsCallThisWrapper(call));
    return prJsCallReturn(call, prJsObjectValue(wrapResponse(realm, clone, signal)));
}

constexpr PrJsMember kResponseMembers[] = {
    jsStaticOperation("error", 0, responseError),
    jsStaticOperation("json", 1, responseJsonStatic),
    jsStaticOperation("redirect", 1, responseRedirect),
    jsAttribute("type", responseString<prFetchResponseTypeName>),
    jsAttribute("url", responseString<prFetchResponseUrl>),
    jsAttribute("redirected", responseRedirected),
    jsAttribute("status", responseStatus),
    jsAttribute("ok", responseOk),
    jsAttribute("statusText", responseStatusText),
    jsAttribute("headers", responseHeaders),
    jsOperation("clone", 0, responseClone),
    jsAttribute("bodyUsed", responseBodyUsed),
    jsOperation("arrayBuffer", 0, responseRead<Reading_ArrayBuffer>),
    jsOperation("blob", 0, responseRead<Reading_Blob>),
    jsOperation("bytes", 0, responseRead<Reading_Bytes>),
    jsOperation("json", 0, responseRead<Reading_Json>),
    jsOperation("text", 0, responseRead<Reading_Text>),
};

// The realm's FormData extraction (PrFetchJsDesc::formData), which the realm keeps, as a body that the realm's script
// reads may be a FormData.
struct FormDataHook {
    bool (*extract)(void* PR_NULLABLE context, PrJsValue value, PrRawString* bytes, PrRawString* type);
    void* PR_NULLABLE context;
};

constexpr char kFormDataKey = 0;

// Reads a FormData's encoding and type into `out`, if `value` is one.
bool readFormData(PrJsRealm* realm, PrJsValue value, PrFetchJsBody* out) {
    const FormDataHook* hook = static_cast<const FormDataHook*>(prJsRealmData(realm, &kFormDataKey));
    return hook != nullptr && hook->extract(hook->context, value, &out->bytes, &out->type);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

bool prFetchJsBodyRead(PrJsRealm* realm, PrJsValue value, PrFetchJsBody* out) {
    *out = {.init = {}, .bytes = prRawStringNull(), .type = prRawStringNull(), .blob = nullptr};
    PrByteView bytes = {};
    if (const PrFetchBlob* blob = prFetchJsBlobFromValue(value)) {
        prFetchBlobRetain(blob);
        out->blob = blob;
        out->init = {.kind = PrFetchBodyKind_Blob, .bytes = {}, .blob = blob};
        return true;
    }
    PrFetchBodyKind kind = PrFetchBodyKind_Bytes;
    bool buffer = false;
    if (!webIdlJsUnionBufferSource(realm, value, &bytes, &buffer))
        return false;
    if (buffer) {
        out->bytes = prRawStringCopy(prStringFromBytes(bytes));
    } else if (readFormData(realm, value, out)) {
        kind = PrFetchBodyKind_Multipart;
    } else if (PrUrlSearchParams* params = prUrlJsSearchParamsFromValue(value)) {
        out->bytes = prUrlSearchParamsToString(params, PrCharset_Utf8);
        kind = PrFetchBodyKind_Form;
    } else {
        PrStringView string = {};
        if (!webIdlJsToUsvString(realm, value, &string))
            return false;
        out->bytes = prRawStringCopy(string);
        kind = PrFetchBodyKind_Text;
    }
    PrStringView held = prRawStringView(&out->bytes);
    out->init = {
        .kind = kind,
        .bytes = prStringBytes(held.data != nullptr ? held : PrStringView{""}),
        .blob = nullptr,
        .multipartType = prRawStringView(&out->type),
    };
    return true;
}

void prFetchJsBodyReset(PrFetchJsBody* body) {
    prRawStringReset(&body->bytes);
    prRawStringReset(&body->type);
    prFetchBlobRelease(body->blob);
    body->blob = nullptr;
}

PrFetchJs* prFetchJsCreate(const PrFetchJsDesc* desc) {
    PrFetchJs* binding = allocZeroed<PrFetchJs>();
    binding->desc = *desc;
    binding->realm = prDomJsRealm(desc->dom);
    PrJsRealm* realm = binding->realm;
    if (desc->formData != nullptr) {
        FormDataHook* hook = allocZeroed<FormDataHook>();
        *hook = {.extract = desc->formData, .context = desc->context};
        prJsRealmSetData(realm, &kFormDataKey, hook, prMemoryFree, nullptr);
    }
    fetchJsDefineBlobs(realm);
    const PrJsClassDesc classes[] = {
        {
            .name = "Headers",
            .hostClass = &kHeadersClass,
            .constructor = headersConstruct,
            .members = kHeadersMembers,
            .memberCount = countOf(kHeadersMembers),
            .flags = PrJsClassFlag_PairIterable,
        },
        {
            .name = "Request",
            .hostClass = &kRequestClass,
            .constructor = requestConstruct,
            .length = 1,
            .members = kRequestMembers,
            .memberCount = countOf(kRequestMembers),
        },
        {
            .name = "Response",
            .hostClass = &kResponseClass,
            .constructor = responseConstruct,
            .members = kResponseMembers,
            .memberCount = countOf(kResponseMembers),
        },
    };
    for (const PrJsClassDesc& classDesc : classes)
        prJsRealmDefineClass(realm, &classDesc, binding);
    return binding;
}

void prFetchJsDestroy(PrFetchJs* PR_NULLABLE binding) {
    prMemoryFree(binding);
}

bool prFetchJsRequestRead(PrFetchJs* binding, PrJsValue input, PrJsValue init,
        PrFetchRequest* PR_NULLABLE* PR_NONNULL request, PrDomAbortSignal* PR_NULLABLE* PR_NONNULL signal) {
    PrJsValue signalValue = prJsUndefined();
    *signal = nullptr;
    if (!makeRequest(binding, input, init, request, &signalValue))
        return false;
    *signal = prDomJsAbortSignalFromValue(signalValue);
    return true;
}

PrJsObject* prFetchJsResponse(PrFetchJs* binding, PrFetchResponse* response, PrDomAbortSignal* PR_NULLABLE signal) {
    PrJsValue signalValue = prJsUndefined();
    if (signal != nullptr)
        signalValue = prJsObjectValue(prDomJsWrap(binding->desc.dom, prDomAbortSignalAsEventTarget(signal)));
    return wrapResponse(binding->realm, response, signalValue);
}

PR_ASSUME_NONNULL_END
