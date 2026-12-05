// The Fetch API's objects (pr/fetch_api.h).

#include "pr/fetch_api.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/count_of.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/sort.h"
#include "pr/span.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/url.h"

PR_ASSUME_NONNULL_BEGIN

using namespace pr;

// A header list (fetch/#concept-header-list) and its guard, and the views of it that its readers ask for, which a
// change makes again.
struct PrFetchHeaders {
    struct Entry {
        PrRawString name;
        PrRawString value;
    };

    uint32_t references;
    PrFetchHeadersGuard guard;
    RawArray<Entry> list;
    RawArray<PrFetchHeader> views;      // the list, as prFetchHeadersList gives it
    RawArray<Entry> sortedEntries;      // the sorted and combined list
    RawArray<PrFetchHeader> sorted;     // its views
    bool viewsCurrent;
    bool sortedCurrent;
};

// A body (fetch/#concept-body), held whole: its bytes, or the null body, and whether a read used it.
struct PrFetchBody {
    PrRawString bytes;
    bool present;
    bool used;
};

// A request (fetch/#concept-request) as a Request holds it. Its referrer is the null string for the client's.
struct PrFetchRequest {
    uint32_t references;
    PrRawString url;
    PrRawString method;
    PrRawString referrer;
    PrRawString integrity;
    PrFetchReferrerPolicy referrerPolicy;
    PrFetchMode mode;
    PrFetchCredentials credentials;
    PrFetchCache cache;
    PrFetchRedirect redirect;
    bool keepalive;
    PrFetchHeaders* headers;
    PrFetchBody body;
};

// A response (fetch/#concept-response) as a Response holds it: a network error's type is error, and the type of one
// that script made is default.
struct PrFetchResponse {
    uint32_t references;
    PrFetchResponseType type;
    bool error;
    bool constructed;
    uint16_t status;
    PrRawString statusText;
    PrRawString url;
    PrFetchHeaders* headers;
    PrFetchBody body;
};

namespace pr_impl {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Names

template <typename T, size_t N>
bool fromName(const PrStringView (&names)[N], PrStringView name, T* out) {
    for (uint32_t i = 0; i < N; ++i) {
        if (name == names[i]) {
            *out = T(i);
            return true;
        }
    }
    return false;
}

// By each enumeration's values.
constexpr PrStringView kModeNames[] = {"no-cors", "cors", "same-origin", "navigate"};
constexpr PrStringView kCredentialsNames[] = {"same-origin", "omit", "include"};
constexpr PrStringView kCacheNames[] = {"default", "no-store", "reload", "no-cache", "force-cache", "only-if-cached"};
constexpr PrStringView kRedirectNames[] = {"follow", "error", "manual"};
constexpr PrStringView kReferrerPolicyNames[] = {
    "", "no-referrer", "no-referrer-when-downgrade", "same-origin", "origin", "strict-origin",
    "origin-when-cross-origin", "strict-origin-when-cross-origin", "unsafe-url",
};

// ---------------------------------------------------------------------------------------------------------------------
// Headers

void clearSorted(PrFetchHeaders* headers) {
    for (uint32_t i = 0; i < headers->sortedEntries.count; ++i) {
        prRawStringReset(&headers->sortedEntries.data[i].name);
        prRawStringReset(&headers->sortedEntries.data[i].value);
    }
    headers->sortedEntries.clear();
}

void changed(PrFetchHeaders* headers) {
    headers->viewsCurrent = false;
    headers->sortedCurrent = false;
}

uint32_t findHeader(const PrFetchHeaders* headers, PrStringView name, uint32_t from = 0) {
    for (uint32_t i = from; i < headers->list.count; ++i) {
        if (prAsciiEqualsFold(prRawStringView(&headers->list.data[i].name), name))
            return i;
    }
    return kArrayMissing;
}

// Appends to `out` the values of the headers named `name`, joined with ", " (fetch/#concept-header-list-get). Returns
// false if there are none.
bool combinedValue(const PrFetchHeaders* headers, PrStringView name, PrTextBuffer* out) {
    bool found = false;
    for (uint32_t i = findHeader(headers, name); i != kArrayMissing; i = findHeader(headers, name, i + 1)) {
        if (found)
            prTextBufferAppend(out, ", ");
        prTextBufferAppend(out, prRawStringView(&headers->list.data[i].value));
        found = true;
    }
    return found;
}

// Appends a header, whose name takes the case of the first header of the name (fetch/#concept-header-list-append).
void appendHeader(PrFetchHeaders* headers, PrStringView name, PrStringView value) {
    uint32_t first = findHeader(headers, name);
    PrStringView kept = first != kArrayMissing ? prRawStringView(&headers->list.data[first].name) : name;
    headers->list.push({.name = prRawStringCopy(kept), .value = prRawStringCopy(value)});
    changed(headers);
}

// Removes the headers named `name` from index `from` on.
void eraseHeaders(PrFetchHeaders* headers, PrStringView name, uint32_t from = 0) {
    for (uint32_t i = findHeader(headers, name, from); i != kArrayMissing; i = findHeader(headers, name, i)) {
        prRawStringReset(&headers->list.data[i].name);
        prRawStringReset(&headers->list.data[i].value);
        headers->list.erase(i);
    }
    changed(headers);
}

// Returns true if `name` is a privileged no-CORS request-header name (fetch/#privileged-no-cors-request-header-name).
bool isPrivilegedNoCors(PrStringView name) {
    return prAsciiEqualsFold(name, "range");
}

// fetch/#headers-validate: Syntax for a name or a value that a header cannot have, and ReadOnly for immutable headers.
// Writes whether the guard ignores the header.
PrStatus validate(const PrFetchHeaders* headers, PrStringView name, PrStringView value, bool* ignored) {
    *ignored = false;
    if (!prFetchIsHeaderName(name) || !prFetchIsHeaderValue(value))
        return PrStatus_Syntax;
    if (headers->guard == PrFetchHeadersGuard_Immutable)
        return PrStatus_ReadOnly;
    *ignored = (headers->guard == PrFetchHeadersGuard_Request && prFetchIsForbiddenRequestHeader(name, value)) ||
        (headers->guard == PrFetchHeadersGuard_Response && prFetchIsForbiddenResponseHeaderName(name));
    return PrStatus_Ok;
}

void copyList(PrFetchHeaders* to, const PrFetchHeaders* from) {
    for (uint32_t i = 0; i < from->list.count; ++i) {
        const PrFetchHeaders::Entry& entry = from->list.data[i];
        to->list.push({
            .name = prRawStringCopy(prRawStringView(&entry.name)),
            .value = prRawStringCopy(prRawStringView(&entry.value)),
        });
    }
    changed(to);
}

void clearList(PrFetchHeaders* headers) {
    for (uint32_t i = 0; i < headers->list.count; ++i) {
        prRawStringReset(&headers->list.data[i].name);
        prRawStringReset(&headers->list.data[i].value);
    }
    headers->list.clear();
    changed(headers);
}

// Appends each header of `from` to `to` through `to`'s guard (fetch/#concept-headers-fill), which may ignore some.
PrStatus fillHeaders(PrFetchHeaders* to, const PrFetchHeaders* from) {
    for (uint32_t i = 0; i < from->list.count; ++i) {
        const PrFetchHeaders::Entry& entry = from->list.data[i];
        PrStatus status = prFetchHeadersAppend(to, prRawStringView(&entry.name), prRawStringView(&entry.value));
        if (status != PrStatus_Ok)
            return status;
    }
    return PrStatus_Ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// Bodies

void bodySet(PrFetchBody* body, PrByteView bytes) {
    prRawStringReset(&body->bytes);
    body->bytes = prRawStringCopy(prStringFromBytes(bytes));
    body->present = true;
    body->used = false;
}

void bodyReset(PrFetchBody* body) {
    prRawStringReset(&body->bytes);
    *body = {};
}

void bodyCopy(PrFetchBody* to, const PrFetchBody* from) {
    bodyReset(to);
    if (from->present)
        bodySet(to, prStringBytes(prRawStringView(&from->bytes)));
}

// Returns true if `status` is a null body status (fetch/#null-body-status).
bool isNullBodyStatus(uint16_t status) {
    return status == 101 || status == 103 || status == 204 || status == 205 || status == 304;
}

// Returns true if `text` matches HTTP's reason-phrase: tabs, spaces, visible ASCII and obs-text (rfc 9112, 4).
bool isReasonPhrase(PrStringView text) {
    for (size_t i = 0; i < text.size; ++i) {
        uint8_t c = uint8_t(text.data[i]);
        if (c != '\t' && c != ' ' && (c < 0x21 || c == 0x7f))
            return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Request

PrFetchRequest* requestCreate() {
    PrFetchRequest* request = allocZeroed<PrFetchRequest>();
    request->references = 1;
    request->method = prRawStringCopy("GET");
    request->mode = PrFetchMode_Cors;
    request->credentials = PrFetchCredentials_SameOrigin;
    request->headers = prFetchHeadersCreate(PrFetchHeadersGuard_Request);
    return request;
}

// Copies `source`'s members, its headers' list among them, but not its body.
void requestCopy(PrFetchRequest* to, const PrFetchRequest* source) {
    prRawStringReplace(&to->url, prRawStringView(&source->url));
    prRawStringReplace(&to->method, prRawStringView(&source->method));
    prRawStringReset(&to->referrer);
    to->referrer = prRawStringClone(&source->referrer);
    prRawStringReset(&to->integrity);
    to->integrity = prRawStringClone(&source->integrity);
    to->referrerPolicy = source->referrerPolicy;
    to->mode = source->mode;
    to->credentials = source->credentials;
    to->cache = source->cache;
    to->redirect = source->redirect;
    to->keepalive = source->keepalive;
    clearList(to->headers);
    copyList(to->headers, source->headers);
    to->headers->guard = source->headers->guard;
}

PrStatus fail(PrStringView* error, PrStringView message) {
    *error = message;
    return PrStatus_InvalidData;
}

// Returns true if any member of `init` is present (fetch/#dom-request: "if init is not empty").
bool initGiven(const PrFetchRequestInit& init) {
    return init.hasBody || init.hasCache || init.hasCredentials || init.headers != nullptr || init.hasIntegrity ||
        init.hasKeepalive || init.hasMethod || init.hasMode || init.hasRedirect || init.hasReferrer ||
        init.hasReferrerPolicy || init.hasWindow;
}

// The steps of fetch/#dom-request that `init` takes, on a request whose members its input gave.
PrStatus applyInit(PrFetchRequest* request, const PrFetchRequestInit& init, const PrUrl* PR_NULLABLE base, PrStringView* error) {
    if (init.hasWindow)
        return fail(error, "A request's window can only be null");
    if (initGiven(init)) {
        // A request that script changes is no navigation's, and comes from the client.
        if (request->mode == PrFetchMode_Navigate)
            request->mode = PrFetchMode_SameOrigin;
        prRawStringReset(&request->referrer);
        request->referrerPolicy = PrFetchReferrerPolicy_Default;
    }
    if (init.hasReferrer) {
        // The empty string is no referrer, and about:client, or a URL of another origin, the client's.
        prRawStringReset(&request->referrer);
        if (init.referrer.size == 0) {
            request->referrer = prRawStringEmpty();
        } else {
            PrUrl* parsed = nullptr;
            if (prUrlCreate(init.referrer, base, PrCharset_Utf8, &parsed) != PrStatus_Ok)
                return fail(error, "Invalid referrer");
            if (prUrlScheme(parsed) != "about" || prUrlPath(parsed) != "client") {
                PrRawString from = prUrlOrigin(parsed);
                PrRawString own = base != nullptr ? prUrlOrigin(base) : prRawStringNull();
                if (prRawStringView(&from) == prRawStringView(&own))
                    request->referrer = prUrlSerialize(parsed, PrUrlSerialization_Whole);
                prRawStringReset(&from);
                prRawStringReset(&own);
            }
            prUrlDestroy(parsed);
        }
    }
    if (init.hasReferrerPolicy)
        request->referrerPolicy = init.referrerPolicy;
    if (init.hasMode) {
        if (init.mode == PrFetchMode_Navigate)
            return fail(error, "A request's mode cannot be navigate");
        request->mode = init.mode;
    }
    if (init.hasCredentials)
        request->credentials = init.credentials;
    if (init.hasCache)
        request->cache = init.cache;
    if (request->cache == PrFetchCache_OnlyIfCached && request->mode != PrFetchMode_SameOrigin)
        return fail(error, "Cache mode only-if-cached needs mode same-origin");
    if (init.hasRedirect)
        request->redirect = init.redirect;
    if (init.hasIntegrity) {
        prRawStringReset(&request->integrity);
        request->integrity = prRawStringCopy(init.integrity);
    }
    if (init.hasKeepalive)
        request->keepalive = init.keepalive;
    if (init.hasMethod) {
        if (!prFetchIsMethod(init.method))
            return fail(error, "Invalid method");
        if (prFetchIsForbiddenMethod(init.method))
            return fail(error, "Forbidden method");
        prRawStringReplace(&request->method, prFetchNormalizeMethod(init.method));
    }
    return PrStatus_Ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// Response

PrFetchResponse* responseCreate(PrFetchHeadersGuard guard) {
    PrFetchResponse* response = allocZeroed<PrFetchResponse>();
    response->references = 1;
    response->headers = prFetchHeadersCreate(guard);
    return response;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// ---------------------------------------------------------------------------------------------------------------------
// Names

bool prFetchModeFromName(PrStringView name, PrFetchMode* out) {
    return fromName(kModeNames, name, out);
}

PrStringView prFetchModeName(PrFetchMode mode) {
    return kModeNames[mode];
}

bool prFetchCredentialsFromName(PrStringView name, PrFetchCredentials* out) {
    return fromName(kCredentialsNames, name, out);
}

PrStringView prFetchCredentialsName(PrFetchCredentials credentials) {
    return kCredentialsNames[credentials];
}

bool prFetchCacheFromName(PrStringView name, PrFetchCache* out) {
    return fromName(kCacheNames, name, out);
}

PrStringView prFetchCacheName(PrFetchCache cache) {
    return kCacheNames[cache];
}

bool prFetchRedirectFromName(PrStringView name, PrFetchRedirect* out) {
    return fromName(kRedirectNames, name, out);
}

PrStringView prFetchRedirectName(PrFetchRedirect redirect) {
    return kRedirectNames[redirect];
}

bool prFetchReferrerPolicyFromName(PrStringView name, PrFetchReferrerPolicy* out) {
    return fromName(kReferrerPolicyNames, name, out);
}

PrStringView prFetchReferrerPolicyName(PrFetchReferrerPolicy policy) {
    return kReferrerPolicyNames[policy];
}

// ---------------------------------------------------------------------------------------------------------------------
// Headers

PrFetchHeaders* prFetchHeadersCreate(PrFetchHeadersGuard guard) {
    PrFetchHeaders* headers = allocZeroed<PrFetchHeaders>();
    headers->references = 1;
    headers->guard = guard;
    return headers;
}

void prFetchHeadersRetain(PrFetchHeaders* headers) {
    ++headers->references;
}

void prFetchHeadersRelease(PrFetchHeaders* PR_NULLABLE headers) {
    if (headers == nullptr || --headers->references != 0)
        return;
    clearList(headers);
    clearSorted(headers);
    headers->list.reset();
    headers->views.reset();
    headers->sortedEntries.reset();
    headers->sorted.reset();
    prMemoryFree(headers);
}

PrFetchHeadersGuard prFetchHeadersGuard(const PrFetchHeaders* headers) {
    return headers->guard;
}

PrStatus prFetchHeadersAppend(PrFetchHeaders* headers, PrStringView name, PrStringView value) {
    value = prFetchNormalizeHeaderValue(value);
    bool ignored = false;
    PrStatus status = validate(headers, name, value, &ignored);
    if (status != PrStatus_Ok || ignored)
        return status;
    if (headers->guard == PrFetchHeadersGuard_RequestNoCors) {
        PrTextBuffer temporary = {};
        if (combinedValue(headers, name, &temporary))
            prTextBufferAppend(&temporary, ", ");
        prTextBufferAppend(&temporary, value);
        bool safelisted = prFetchIsNoCorsSafelistedRequestHeader(name, prTextBufferView(&temporary));
        prTextBufferReset(&temporary);
        if (!safelisted)
            return PrStatus_Ok;
    }
    appendHeader(headers, name, value);
    if (headers->guard == PrFetchHeadersGuard_RequestNoCors)
        eraseHeaders(headers, "range");
    return PrStatus_Ok;
}

PrStatus prFetchHeadersDelete(PrFetchHeaders* headers, PrStringView name) {
    bool ignored = false;
    PrStatus status = validate(headers, name, "", &ignored);
    if (status != PrStatus_Ok || ignored)
        return status;
    if (headers->guard == PrFetchHeadersGuard_RequestNoCors && !prFetchIsNoCorsSafelistedRequestHeaderName(name) &&
            !isPrivilegedNoCors(name))
        return PrStatus_Ok;
    eraseHeaders(headers, name);
    if (headers->guard == PrFetchHeadersGuard_RequestNoCors)
        eraseHeaders(headers, "range");
    return PrStatus_Ok;
}

PrStatus prFetchHeadersSet(PrFetchHeaders* headers, PrStringView name, PrStringView value) {
    value = prFetchNormalizeHeaderValue(value);
    bool ignored = false;
    PrStatus status = validate(headers, name, value, &ignored);
    if (status != PrStatus_Ok || ignored)
        return status;
    if (headers->guard == PrFetchHeadersGuard_RequestNoCors && !prFetchIsNoCorsSafelistedRequestHeader(name, value))
        return PrStatus_Ok;
    uint32_t first = findHeader(headers, name);
    if (first == kArrayMissing) {
        appendHeader(headers, name, value);
    } else {
        prRawStringReplace(&headers->list.data[first].value, value);
        eraseHeaders(headers, name, first + 1);
    }
    if (headers->guard == PrFetchHeadersGuard_RequestNoCors)
        eraseHeaders(headers, "range");
    return PrStatus_Ok;
}

PrStatus prFetchHeadersValue(const PrFetchHeaders* headers, PrStringView name, PrRawString* out) {
    *out = prRawStringNull();
    if (!prFetchIsHeaderName(name))
        return PrStatus_Syntax;
    PrTextBuffer combined = {};
    if (combinedValue(headers, name, &combined))
        *out = prRawStringCopy(prTextBufferView(&combined));
    prTextBufferReset(&combined);
    return PrStatus_Ok;
}

PrStatus prFetchHeadersHas(const PrFetchHeaders* headers, PrStringView name, bool* out) {
    *out = false;
    if (!prFetchIsHeaderName(name))
        return PrStatus_Syntax;
    *out = findHeader(headers, name) != kArrayMissing;
    return PrStatus_Ok;
}

uint32_t prFetchHeadersSetCookieCount(const PrFetchHeaders* headers) {
    uint32_t count = 0;
    for (uint32_t i = findHeader(headers, "set-cookie"); i != kArrayMissing; i = findHeader(headers, "set-cookie", i + 1))
        ++count;
    return count;
}

PrStringView prFetchHeadersSetCookie(const PrFetchHeaders* headers, uint32_t index) {
    for (uint32_t i = findHeader(headers, "set-cookie"); i != kArrayMissing; i = findHeader(headers, "set-cookie", i + 1)) {
        if (index-- == 0)
            return prRawStringView(&headers->list.data[i].value);
    }
    return {nullptr, 0};
}

const PrFetchHeader* PR_NULLABLE prFetchHeadersList(PrFetchHeaders* headers, uint32_t* count) {
    if (!headers->viewsCurrent) {
        headers->views.clear();
        for (uint32_t i = 0; i < headers->list.count; ++i) {
            const PrFetchHeaders::Entry& entry = headers->list.data[i];
            headers->views.push({.name = prRawStringView(&entry.name), .value = prRawStringView(&entry.value)});
        }
        headers->viewsCurrent = true;
    }
    *count = headers->views.count;
    return headers->views.data;
}

const PrFetchHeader* PR_NULLABLE prFetchHeadersSorted(PrFetchHeaders* headers, uint32_t* count) {
    if (!headers->sortedCurrent) {
        clearSorted(headers);
        headers->sorted.clear();
        // fetch/#concept-header-list-sort-and-combine: the names lowered and sorted, stably, so that the values of a
        // name keep their order, each Set-Cookie as an entry of its own and any other name's values combined.
        RawArray<PrRawString> lowered{};
        RawArray<uint32_t> order{};
        for (uint32_t i = 0; i < headers->list.count; ++i) {
            PrTextBuffer name = {};
            prTextBufferAppend(&name, prRawStringView(&headers->list.data[i].name));
            prTextBufferAsciiLower(&name);
            lowered.push(prRawStringCopy(prTextBufferView(&name)));
            prTextBufferReset(&name);
            order.push(i);
        }
        stableSortItems(Span<uint32_t>{order.data, order.count}, [&](uint32_t x, uint32_t y) {
            return prStringCompare(prRawStringView(&lowered.data[x]), prRawStringView(&lowered.data[y])) < 0;
        });
        for (uint32_t at = 0; at < order.count;) {
            PrStringView name = prRawStringView(&lowered.data[order.data[at]]);
            uint32_t end = at + 1;
            while (end < order.count && prRawStringView(&lowered.data[order.data[end]]) == name)
                ++end;
            bool setCookie = name == "set-cookie";
            PrTextBuffer value = {};
            for (uint32_t k = at; k < end; ++k) {
                if (!setCookie && k != at)
                    prTextBufferAppend(&value, ", ");
                prTextBufferAppend(&value, prRawStringView(&headers->list.data[order.data[k]].value));
                if (setCookie || k + 1 == end) {
                    headers->sortedEntries.push({
                        .name = prRawStringCopy(name),
                        .value = prRawStringCopy(prTextBufferView(&value)),
                    });
                    prTextBufferClear(&value);
                }
            }
            prTextBufferReset(&value);
            at = end;
        }
        for (PrRawString& name : lowered)
            prRawStringReset(&name);
        lowered.reset();
        order.reset();
        for (uint32_t i = 0; i < headers->sortedEntries.count; ++i) {
            const PrFetchHeaders::Entry& entry = headers->sortedEntries.data[i];
            headers->sorted.push({.name = prRawStringView(&entry.name), .value = prRawStringView(&entry.value)});
        }
        headers->sortedCurrent = true;
    }
    *count = headers->sorted.count;
    return headers->sorted.data;
}

// ---------------------------------------------------------------------------------------------------------------------
// Bodies

PrByteView prFetchBodyInitBytes(const PrFetchBodyInit* init) {
    if (init->kind == PrFetchBodyKind_Blob && init->blob != nullptr)
        return prFetchBlobBytes(init->blob);
    return init->bytes;
}

PrStringView prFetchBodyInitType(const PrFetchBodyInit* init) {
    switch (init->kind) {
        case PrFetchBodyKind_Blob: {
            PrStringView type = init->blob != nullptr ? prFetchBlobType(init->blob) : PrStringView{nullptr, 0};
            return type.size != 0 ? type : PrStringView{nullptr, 0};
        }
        case PrFetchBodyKind_Form: return "application/x-www-form-urlencoded;charset=UTF-8";
        case PrFetchBodyKind_Multipart: return init->multipartType;
        case PrFetchBodyKind_Text: return "text/plain;charset=UTF-8";
        case PrFetchBodyKind_Json: return "application/json";
        default: return {nullptr, 0};
    }
}

bool prFetchBodyIsNull(const PrFetchBody* body) {
    return !body->present;
}

bool prFetchBodyIsUsed(const PrFetchBody* body) {
    return body->used;
}

PrStatus prFetchBodyConsume(PrFetchBody* body, PrByteView* out) {
    *out = prStringBytes("");
    if (body->used)
        return PrStatus_InvalidState;
    if (!body->present)
        return PrStatus_Ok;
    body->used = true;
    PrStringView bytes = prRawStringView(&body->bytes);
    *out = prStringBytes(bytes.data != nullptr ? bytes : PrStringView{""});
    return PrStatus_Ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// Request

PrStatus prFetchRequestCreate(PrFetchRequest* PR_NULLABLE source, PrStringView url, PrStringView baseUrl,
        const PrFetchRequestInit* PR_NULLABLE init, PrFetchRequest* PR_NULLABLE* PR_NONNULL out,
        PrStringView* PR_NONNULL error) {
    *out = nullptr;
    *error = {};
    PrFetchRequestInit empty = {};
    const PrFetchRequestInit& given = init != nullptr ? *init : empty;
    PrUrl* base = nullptr;
    if (baseUrl.data != nullptr)
        prUrlCreate(baseUrl, nullptr, PrCharset_Utf8, &base);
    PrFetchRequest* request = requestCreate();
    PrStatus status = PrStatus_Ok;
    if (source != nullptr) {
        requestCopy(request, source);
    } else {
        // The URL parses before init's members are taken, so that its error comes first.
        PrUrl* parsed = nullptr;
        bool valid = prUrlCreate(url, base, PrCharset_Utf8, &parsed) == PrStatus_Ok;
        if (!valid)
            status = fail(error, "Invalid URL");
        else if (prUrlUsername(parsed).size != 0 || prUrlPassword(parsed).size != 0)
            status = fail(error, "A request's URL cannot have credentials");
        else
            request->url = prUrlSerialize(parsed, PrUrlSerialization_Whole);
        prUrlDestroy(parsed);
    }
    if (status == PrStatus_Ok)
        status = applyInit(request, given, base, error);
    prUrlDestroy(base);

    // The headers: init's, or else the input's, appended through the request's guard if init was given.
    if (status == PrStatus_Ok && initGiven(given)) {
        PrFetchHeaders* from = prFetchHeadersCreate(PrFetchHeadersGuard_None);
        copyList(from, given.headers != nullptr ? given.headers : request->headers);
        clearList(request->headers);
        request->headers->guard = PrFetchHeadersGuard_Request;
        if (request->mode == PrFetchMode_NoCors) {
            if (!prFetchIsCorsSafelistedMethod(prRawStringView(&request->method)))
                status = fail(error, "A no-cors request's method must be GET, HEAD or POST");
            request->headers->guard = PrFetchHeadersGuard_RequestNoCors;
        }
        if (status == PrStatus_Ok && fillHeaders(request->headers, from) != PrStatus_Ok)
            status = fail(error, "Invalid header");
        prFetchHeadersRelease(from);
    } else if (status == PrStatus_Ok && request->mode == PrFetchMode_NoCors) {
        request->headers->guard = PrFetchHeadersGuard_RequestNoCors;
    }

    // The body: init's, or else the input's, which the new request takes.
    PrStringView method = prRawStringView(&request->method);
    bool sourceBody = source != nullptr && source->body.present && !given.hasBody;
    if (status == PrStatus_Ok && (given.hasBody || sourceBody) && (method == "GET" || method == "HEAD"))
        status = fail(error, "A GET or HEAD request cannot have a body");
    if (status == PrStatus_Ok && given.hasBody) {
        bodySet(&request->body, prFetchBodyInitBytes(&given.body));
        PrStringView type = prFetchBodyInitType(&given.body);
        if (type.data != nullptr && findHeader(request->headers, "content-type") == kArrayMissing)
            appendHeader(request->headers, "Content-Type", type);
    } else if (status == PrStatus_Ok && sourceBody) {
        if (source->body.used) {
            status = fail(error, "The request's body has already been read");
        } else {
            bodySet(&request->body, prStringBytes(prRawStringView(&source->body.bytes)));
            source->body.used = true;
        }
    }
    if (status != PrStatus_Ok) {
        prFetchRequestRelease(request);
        return status;
    }
    *out = request;
    return PrStatus_Ok;
}

void prFetchRequestRetain(PrFetchRequest* request) {
    ++request->references;
}

void prFetchRequestRelease(PrFetchRequest* PR_NULLABLE request) {
    if (request == nullptr || --request->references != 0)
        return;
    prRawStringReset(&request->url);
    prRawStringReset(&request->method);
    prRawStringReset(&request->referrer);
    prRawStringReset(&request->integrity);
    prFetchHeadersRelease(request->headers);
    bodyReset(&request->body);
    prMemoryFree(request);
}

PrStringView prFetchRequestUrl(const PrFetchRequest* request) {
    return prRawStringView(&request->url);
}

PrStringView prFetchRequestMethod(const PrFetchRequest* request) {
    return prRawStringView(&request->method);
}

PrFetchHeaders* prFetchRequestHeaders(PrFetchRequest* request) {
    return request->headers;
}

PrStringView prFetchRequestReferrer(const PrFetchRequest* request) {
    if (prRawStringIsNull(&request->referrer))
        return "about:client";
    PrStringView referrer = prRawStringView(&request->referrer);
    return referrer.data != nullptr ? referrer : PrStringView{""};
}

PrFetchReferrerPolicy prFetchRequestReferrerPolicy(const PrFetchRequest* request) {
    return request->referrerPolicy;
}

PrFetchMode prFetchRequestMode(const PrFetchRequest* request) {
    return request->mode;
}

PrFetchCredentials prFetchRequestCredentials(const PrFetchRequest* request) {
    return request->credentials;
}

PrFetchCache prFetchRequestCache(const PrFetchRequest* request) {
    return request->cache;
}

PrFetchRedirect prFetchRequestRedirect(const PrFetchRequest* request) {
    return request->redirect;
}

PrStringView prFetchRequestIntegrity(const PrFetchRequest* request) {
    PrStringView integrity = prRawStringView(&request->integrity);
    return integrity.data != nullptr ? integrity : PrStringView{""};
}

bool prFetchRequestKeepalive(const PrFetchRequest* request) {
    return request->keepalive;
}

PrFetchBody* prFetchRequestBody(PrFetchRequest* request) {
    return &request->body;
}

PrStatus prFetchRequestClone(PrFetchRequest* request, PrFetchRequest* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    if (request->body.used)
        return PrStatus_InvalidState;
    PrFetchRequest* clone = requestCreate();
    requestCopy(clone, request);
    bodyCopy(&clone->body, &request->body);
    *out = clone;
    return PrStatus_Ok;
}

PrStatus prFetchRequestToClient(PrFetchRequest* request, PrFetchInitiator initiator, PrFetchClientRequest* out) {
    if (request->body.used)
        return PrStatus_InvalidState;
    uint32_t headerCount = 0;
    const PrFetchHeader* headers = prFetchHeadersList(request->headers, &headerCount);
    PrStringView method = prRawStringView(&request->method);
    PrStringView body = prRawStringView(&request->body.bytes);
    *out = PrFetchClientRequest{
        .url = prRawStringView(&request->url),
        .method = method == "GET" ? PrStringView{nullptr, 0} : method,
        .headers = headers,
        .headerCount = headerCount,
        .body = request->body.present ? prStringBytes(body.data != nullptr ? body : PrStringView{""}) : PrByteView{},
        .mode = request->mode,
        .credentials = request->credentials,
        .redirect = request->redirect,
        .initiator = initiator,
        .referrerPolicy = request->referrerPolicy,
        .referrer = prRawStringIsNull(&request->referrer) ? PrStringView{nullptr, 0} : prFetchRequestReferrer(request),
        .keepalive = request->keepalive,
    };
    if (request->body.present)
        request->body.used = true;
    return PrStatus_Ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// Response

PrStatus prFetchResponseCreate(const PrFetchBodyInit* PR_NULLABLE body, const PrFetchResponseInit* PR_NULLABLE init,
        PrFetchResponse* PR_NULLABLE* PR_NONNULL out, PrStringView* PR_NONNULL error) {
    *out = nullptr;
    PrFetchResponseInit defaults = {};
    const PrFetchResponseInit& given = init != nullptr ? *init : defaults;
    // fetch/#initialize-a-response
    if (PrStatus checked = prFetchResponseInitCheck(&given, error); checked != PrStatus_Ok)
        return checked;
    uint16_t status = given.hasStatus ? given.status : 200;
    PrStringView statusText = given.hasStatusText ? given.statusText : PrStringView{""};
    if (body != nullptr && isNullBodyStatus(status))
        return fail(error, "A response with this status cannot have a body");
    PrFetchResponse* response = responseCreate(PrFetchHeadersGuard_Response);
    response->constructed = true;
    response->status = status;
    response->statusText = prRawStringCopy(statusText);
    if (given.headers != nullptr && fillHeaders(response->headers, given.headers) != PrStatus_Ok) {
        prFetchResponseRelease(response);
        return fail(error, "Invalid header");
    }
    if (body != nullptr) {
        bodySet(&response->body, prFetchBodyInitBytes(body));
        PrStringView type = prFetchBodyInitType(body);
        if (type.data != nullptr && findHeader(response->headers, "content-type") == kArrayMissing)
            appendHeader(response->headers, "Content-Type", type);
    }
    *out = response;
    return PrStatus_Ok;
}

PrStatus prFetchResponseInitCheck(const PrFetchResponseInit* PR_NULLABLE init, PrStringView* PR_NONNULL error) {
    *error = {};
    uint16_t status = init != nullptr && init->hasStatus ? init->status : 200;
    PrStringView statusText = init != nullptr && init->hasStatusText ? init->statusText : PrStringView{""};
    if (status < 200 || status > 599) {
        *error = "The status must be in the range 200 to 599";
        return PrStatus_OutOfRange;
    }
    if (!isReasonPhrase(statusText))
        return fail(error, "Invalid statusText");
    return PrStatus_Ok;
}

PrFetchResponse* prFetchResponseCreateError(void) {
    PrFetchResponse* response = responseCreate(PrFetchHeadersGuard_Immutable);
    response->error = true;
    return response;
}

PrStatus prFetchResponseCreateRedirect(PrStringView url, PrStringView baseUrl, uint16_t status,
        PrFetchResponse* PR_NULLABLE* PR_NONNULL out, PrStringView* PR_NONNULL error) {
    *out = nullptr;
    *error = {};
    PrUrl* base = nullptr;
    if (baseUrl.size != 0)
        prUrlCreate(baseUrl, nullptr, PrCharset_Utf8, &base);
    PrUrl* parsed = nullptr;
    bool valid = prUrlCreate(url, base, PrCharset_Utf8, &parsed) == PrStatus_Ok;
    prUrlDestroy(base);
    if (!valid)
        return fail(error, "Invalid URL");
    if (!prFetchIsRedirectStatus(status)) {
        prUrlDestroy(parsed);
        *error = "The status is not a redirect status";
        return PrStatus_OutOfRange;
    }
    PrFetchResponse* response = responseCreate(PrFetchHeadersGuard_Immutable);
    response->constructed = true;
    response->status = status;
    response->statusText = prRawStringCopy("");
    PrRawString location = prUrlSerialize(parsed, PrUrlSerialization_Whole);
    appendHeader(response->headers, "Location", prRawStringView(&location));
    prRawStringReset(&location);
    prUrlDestroy(parsed);
    *out = response;
    return PrStatus_Ok;
}

PrFetchResponse* prFetchResponseCreateFromResult(const PrFetchResult* result) {
    PrFetchResponse* response = responseCreate(PrFetchHeadersGuard_None);
    for (uint32_t i = 0; i < result->headerCount; ++i)
        appendHeader(response->headers, result->headers[i].name, result->headers[i].value);
    response->headers->guard = PrFetchHeadersGuard_Immutable;
    response->type = result->type;
    response->status = result->responseStatus;
    response->url = prRawStringCopy(result->url);
    bool opaque = result->type == PrFetchResponseType_Opaque || result->type == PrFetchResponseType_OpaqueRedirect;
    if (!opaque && !isNullBodyStatus(result->responseStatus))
        bodySet(&response->body, result->body);
    return response;
}

void prFetchResponseRetain(PrFetchResponse* response) {
    ++response->references;
}

void prFetchResponseRelease(PrFetchResponse* PR_NULLABLE response) {
    if (response == nullptr || --response->references != 0)
        return;
    prRawStringReset(&response->statusText);
    prRawStringReset(&response->url);
    prFetchHeadersRelease(response->headers);
    bodyReset(&response->body);
    prMemoryFree(response);
}

PrStringView prFetchResponseTypeName(const PrFetchResponse* response) {
    if (response->error)
        return "error";
    if (response->constructed)
        return "default";
    switch (response->type) {
        case PrFetchResponseType_Cors: return "cors";
        case PrFetchResponseType_Opaque: return "opaque";
        case PrFetchResponseType_OpaqueRedirect: return "opaqueredirect";
        default: return "basic";
    }
}

PrStringView prFetchResponseUrl(const PrFetchResponse* response) {
    PrStringView url = prRawStringView(&response->url);
    return url.data != nullptr ? url : PrStringView{""};
}

uint16_t prFetchResponseStatus(const PrFetchResponse* response) {
    return response->status;
}

PrStringView prFetchResponseStatusText(const PrFetchResponse* response) {
    PrStringView text = prRawStringView(&response->statusText);
    return text.data != nullptr ? text : PrStringView{""};
}

PrFetchHeaders* prFetchResponseHeaders(PrFetchResponse* response) {
    return response->headers;
}

PrFetchBody* prFetchResponseBody(PrFetchResponse* response) {
    return &response->body;
}

PrStatus prFetchResponseClone(PrFetchResponse* response, PrFetchResponse* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    if (response->body.used)
        return PrStatus_InvalidState;
    PrFetchResponse* clone = responseCreate(PrFetchHeadersGuard_None);
    copyList(clone->headers, response->headers);
    clone->headers->guard = response->headers->guard;
    clone->type = response->type;
    clone->error = response->error;
    clone->constructed = response->constructed;
    clone->status = response->status;
    clone->statusText = prRawStringClone(&response->statusText);
    clone->url = prRawStringClone(&response->url);
    bodyCopy(&clone->body, &response->body);
    *out = clone;
    return PrStatus_Ok;
}

PR_ASSUME_NONNULL_END
