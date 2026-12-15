// Fetches: resources requested by URL, as the web's documents and APIs request them.

#include "pr/fetch.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/assert.h"
#include "pr/fetch_backend.h"
#include "pr/memory.h"
#include "pr/mime.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"
#include "pr/string_trim.h"
#include "pr/text_buffer.h"
#include "pr/time.h"
#include "pr/url.h"

namespace pr_impl {

// An owned header list: copies of the names and values, and views of them in the same order.
struct FetchHeaderList {
    RawArray<PrRawString> names;
    RawArray<PrRawString> values;
    RawArray<PrFetchHeader> views;
};

namespace {

// Appends `value` to `combined`, the null string or the values of the headers before it of the same name, as header
// list combination appends it (fetch/#concept-header-list-combine).
void appendCombined(PrRawString* combined, PrStringView value) {
    if (prRawStringIsNull(combined)) {
        *combined = prRawStringCopy(value);
        return;
    }
    prRawStringAppend(combined, ", ");
    prRawStringAppend(combined, value);
}

// Returns the value that starts at `*at` in `values`, split as fetch/#header-value-get-decode-and-split splits values.
// The value ends at the first comma outside a quoted string, and the tabs and spaces around it are removed. Moves `*at`
// past the comma, or past the end of `values` after the last value.
PrStringView nextHeaderValue(PrStringView values, size_t* at) {
    size_t start = *at;
    size_t position = start;
    while (position < values.size && values.data[position] != ',') {
        if (values.data[position] != '"') {
            ++position;
            continue;
        }
        // A quoted string runs to its closing quote, past any character that a backslash escapes, or to the end.
        ++position;
        while (position < values.size && values.data[position] != '"') {
            if (values.data[position] == '\\')
                ++position;
            ++position;
        }
        if (position < values.size)
            ++position;
    }
    if (position > values.size)
        position = values.size;
    *at = position + 1;
    return stringTrimBy(prStringSlice(values, start, position - start), prAsciiIsTabOrSpace);
}

bool isToken(PrStringView text) {
    if (text.size == 0)
        return false;
    for (size_t i = 0; i < text.size; ++i) {
        if (!prAsciiIsHttpToken(text.data[i]))
            return false;
    }
    return true;
}

// Returns true if `value` has a CORS-unsafe request-header byte (fetch/#cors-unsafe-request-header-byte).
bool hasUnsafeHeaderByte(PrStringView value) {
    for (size_t i = 0; i < value.size; ++i) {
        uint8_t c = uint8_t(value.data[i]);
        if ((c < 0x20 && c != '\t') || c == '"' || c == '(' || c == ')' || c == ':' || c == '<' || c == '>' ||
                c == '?' || c == '@' || c == '[' || c == '\\' || c == ']' || c == '{' || c == '}' || c == 0x7f)
            return true;
    }
    return false;
}

// Returns true if a Range header's value is a simple range (fetch/#simple-range-header-value): one range of bytes, from
// a first byte to an optional last byte that does not precede it.
bool isSimpleRange(PrStringView value) {
    if (!prStringStartsWith(value, "bytes="))
        return false;
    size_t at = 6;
    uint64_t first = 0;
    size_t start = at;
    while (at < value.size && prAsciiIsDigit(value.data[at]) && at - start < 19)
        first = first * 10 + uint64_t(value.data[at++] - '0');
    if (at == start || at == value.size || value.data[at] != '-')
        return false;
    ++at;
    start = at;
    uint64_t last = 0;
    while (at < value.size && prAsciiIsDigit(value.data[at]) && at - start < 19)
        last = last * 10 + uint64_t(value.data[at++] - '0');
    return at == value.size && (at == start || first <= last);
}

// Returns true if `visit` returns true for an item of the comma-separated list `value`, as
// fetch/#header-value-get-decode-and-split splits it: each without the HTTP tab or space around it, and with each
// quoted string as its contents, unescaped. A comma inside a quoted string does not separate items.
template <typename Visit>
bool anyListItem(PrStringView value, Visit visit) {
    PrTextBuffer item = {};
    bool found = false;
    for (size_t i = 0; !found && i <= value.size; ++i) {
        if (i < value.size && value.data[i] == '"') {
            // fetch/#collect-an-http-quoted-string, with only its contents kept.
            for (++i; i < value.size && value.data[i] != '"'; ++i) {
                if (value.data[i] == '\\' && i + 1 < value.size)
                    ++i;
                prTextBufferAppendChar(&item, value.data[i]);
            }
            continue;
        }
        if (i < value.size && value.data[i] != ',') {
            prTextBufferAppendChar(&item, value.data[i]);
            continue;
        }
        found = visit(stringTrimBy(prTextBufferView(&item), prAsciiIsTabOrSpace));
        prTextBufferClear(&item);
    }
    prTextBufferReset(&item);
    return found;
}

// The value of a Cross-Origin-Resource-Policy header (fetch/#http-cross-origin-resource-policy). None stands for a
// missing or unrecognized value.
enum {
    ResourcePolicy_None,
    ResourcePolicy_SameOrigin,
    ResourcePolicy_SameSite,
    ResourcePolicy_CrossOrigin,
};
typedef uint8_t ResourcePolicy;

// The parts of a cross-origin resource policy check that both of its internal checks read.
struct ResourcePolicyCheck {
    const PrFetchCorpCheckDesc* desc;
    const PrUrl* url;               // the response's URL
    PrStringView urlOrigin;         // the serialized origin of the response's URL
    ResourcePolicy policy;
    bool sameSite;                  // true if the document or worker is same site with the response (isSameSite)
};

// Returns true if a document or worker of the serialized `origin` is same site with a response at `url`
// (html/#same-site), as the policy same-site requires. A response from an https URL is same site only for an https
// origin.
bool isSameSite(PrStringView origin, const PrUrl* url) {
    PrUrl* parsed = nullptr;
    if (origin == "null" || prUrlCreate(origin, nullptr, PrCharset_Utf8, &parsed) != PrStatus_Ok)
        return false;
    bool sameSite =
        prUrlHost(url).data != nullptr && prUrlHostsAreSchemelesslySameSite(prUrlHost(parsed), prUrlHost(url)) &&
        (prUrlScheme(parsed) == "https" || prUrlScheme(url) != "https");
    prUrlDestroy(parsed);
    return sameSite;
}

// Runs fetch/#cross-origin-resource-policy-internal-check under `embedderPolicy`.
bool resourcePolicyAllows(const ResourcePolicyCheck& check, PrFetchEmbedderPolicy embedderPolicy) {
    bool forNavigation = (check.desc->flags & PrFetchCorpCheckFlag_ForNavigation) != 0;
    bool includesCredentials = (check.desc->flags & PrFetchCorpCheckFlag_IncludesCredentials) != 0;
    if (forNavigation && embedderPolicy == PrFetchEmbedderPolicy_UnsafeNone)
        return true;
    ResourcePolicy policy = check.policy;
    if (policy == ResourcePolicy_None) {
        if (embedderPolicy == PrFetchEmbedderPolicy_RequireCorp ||
                (embedderPolicy == PrFetchEmbedderPolicy_Credentialless && (includesCredentials || forNavigation)))
            policy = ResourcePolicy_SameOrigin;
    }
    switch (policy) {
        case ResourcePolicy_None:
        case ResourcePolicy_CrossOrigin:
            return true;
        case ResourcePolicy_SameOrigin:
            return check.desc->origin != "null" && check.desc->origin == check.urlOrigin;
        case ResourcePolicy_SameSite:
            break;
    }
    return check.sameSite;
}

// Returns the value of the header named `name` in `headers` if there is exactly one, or the null view otherwise.
PrStringView onlyHeader(const PrFetchHeader* PR_NULLABLE headers, uint32_t count, PrStringView name) {
    PrStringView found{nullptr, 0};
    for (uint32_t i = 0; i < count; ++i) {
        if (!prAsciiEqualsFold(headers[i].name, name))
            continue;
        if (found.data != nullptr)
            return PrStringView{nullptr, 0};
        found = headers[i].value;
    }
    return found;
}

// Returns true if the final response is not blocked by its MIME type (fetch/#main-fetch).
bool passesMimeTypeChecks(const PrFetchResponseCheck& check) {
    if (check.destination != PrFetchDestination_Script && check.destination != PrFetchDestination_Style)
        return true;
    PrRawString types = prFetchHeaderListCombined(check.headers, check.headerCount, "content-type");
    PrRawString options = prFetchHeaderListCombined(check.headers, check.headerCount, "x-content-type-options");
    PrMimeType* type = nullptr;
    prFetchExtractMimeType(prRawStringView(&types), &type);
    bool blocked = prFetchIsBlockedByMimeType(check.destination, type, prFetchIsNoSniff(prRawStringView(&options)));
    prMimeTypeDestroy(type);
    prRawStringReset(&types);
    prRawStringReset(&options);
    return !blocked;
}

} // namespace
} // namespace pr_impl

using namespace pr_impl;

struct PrFetchHeaderList : FetchHeaderList {};

PrStringView prFetchInitiatorName(PrFetchInitiator initiator) {
    constexpr PrStringView kNames[] = {
        "other", "audio", "beacon", "css", "embed", "fetch", "frame", "iframe", "image", "img", "input", "link",
        "navigation", "object", "script", "track", "video", "xmlhttprequest",
    };
    PR_ASSERT(initiator <= PrFetchInitiator_XmlHttpRequest);
    return kNames[initiator];
}

bool prFetchEmbedderPolicyIsolates(PrFetchEmbedderPolicy policy) {
    return policy == PrFetchEmbedderPolicy_RequireCorp || policy == PrFetchEmbedderPolicy_Credentialless;
}

bool prFetchCrossOriginResourcePolicyAllows(const PrFetchCorpCheckDesc* desc) {
    PrUrl* url = nullptr;
    if (prUrlCreate(desc->url, nullptr, PrCharset_Utf8, &url) != PrStatus_Ok)
        return false;
    PrRawString urlOrigin = prUrlOrigin(url);
    ResourcePolicyCheck check{.desc = desc, .url = url, .urlOrigin = prRawStringView(&urlOrigin)};
    // The value is case-sensitive. Several headers combine into a list, which matches no value.
    if (desc->policy == "same-origin")
        check.policy = ResourcePolicy_SameOrigin;
    else if (desc->policy == "same-site")
        check.policy = ResourcePolicy_SameSite;
    else if (desc->policy == "cross-origin")
        check.policy = ResourcePolicy_CrossOrigin;
    if (check.policy == ResourcePolicy_SameSite)
        check.sameSite = isSameSite(desc->origin, url);
    // A response that the check refuses under the embedder policy unsafe-none is refused under every embedder policy.
    bool allowed = resourcePolicyAllows(check, PrFetchEmbedderPolicy_UnsafeNone) &&
        resourcePolicyAllows(check, desc->embedderPolicy);
    prRawStringReset(&urlOrigin);
    prUrlDestroy(url);
    return allowed;
}

bool prFetchPassesCors(const PrFetchHeader* PR_NULLABLE headers, uint32_t count, PrFetchCredentials credentials,
        PrStringView origin) {
    PrStringView allowed = onlyHeader(headers, count, "access-control-allow-origin");
    if (allowed.data == nullptr)
        return false;
    bool include = credentials == PrFetchCredentials_Include;
    if (!include && allowed == "*")
        return true;
    if (allowed != origin)
        return false;
    return !include || onlyHeader(headers, count, "access-control-allow-credentials") == "true";
}

bool prFetchIncludesCredentials(PrFetchCredentials credentials, PrFetchMode mode, PrFetchEmbedderPolicy embedderPolicy,
        PrFetchResponseType tainting) {
    bool same = tainting == PrFetchResponseType_Basic;
    bool included = credentials == PrFetchCredentials_Include || (credentials == PrFetchCredentials_SameOrigin && same);
    bool allowed = mode != PrFetchMode_NoCors || embedderPolicy != PrFetchEmbedderPolicy_Credentialless || same;
    return included && allowed;
}

bool prFetchAdmitsResponse(const PrFetchResponseCheck* check) {
    if (check->tainting == PrFetchResponseType_Cors &&
            !prFetchPassesCors(check->headers, check->headerCount, check->credentials, check->corsOrigin))
        return false;
    if (check->tainting == PrFetchResponseType_Opaque) {
        PrFetchCorpCheckDesc desc{
            .origin = check->origin,
            .embedderPolicy = check->embedderPolicy,
            .url = check->url,
            .policy = onlyHeader(check->headers, check->headerCount, "cross-origin-resource-policy"),
        };
        if (check->includesCredentials)
            desc.flags = PrFetchCorpCheckFlag_IncludesCredentials;
        if (!prFetchCrossOriginResourcePolicyAllows(&desc))
            return false;
    }
    return check->redirectFollowed || passesMimeTypeChecks(*check);
}

void prFetchNetworkDestroy(PrFetchNetwork* PR_NULLABLE fetcher) {
    if (fetcher != nullptr)
        fetcher->destroyFn(fetcher);
}

PrStringView prFetchNetworkUserAgent(const PrFetchNetwork* fetcher) {
    return fetcher->userAgentFn(fetcher);
}

PrNet* prFetchNetworkNet(const PrFetchNetwork* fetcher) {
    return fetcher->netFn(fetcher);
}

const PrClock* prFetchNetworkClock(const PrFetchNetwork* fetcher) {
    return fetcher->clockFn(fetcher);
}

uint32_t prFetchNetworkFetchCount(const PrFetchNetwork* fetcher) {
    return fetcher->fetchCountFn(fetcher);
}

PrStatus prFetchCreate(PrFetchNetwork* fetcher, const PrFetchRequestDesc* desc, PrFetchFn PR_NULLABLE event,
        void* PR_NULLABLE context, PrFetch* PR_NULLABLE* PR_NONNULL out) {
    PR_ASSERT(desc->headers != nullptr || desc->headerCount == 0);
    PR_ASSERT(desc->body.data != nullptr || desc->body.size == 0);
    PR_ASSERT(desc->destination <= PrFetchDestination_Json && desc->redirect <= PrFetchRedirect_Manual);
    PR_ASSERT(desc->mode <= PrFetchMode_Navigate && desc->credentials <= PrFetchCredentials_Include);
    PR_ASSERT(desc->referrerPolicy <= PrFetchReferrerPolicy_UnsafeUrl);
    *out = nullptr;
    PrStatus status = fetcher->fetchCreateFn(fetcher, desc, event, context, out);
    PR_ASSERT(status != PrStatus_Ok || *out != nullptr);
    return status;
}

void prFetchDestroy(PrFetch* PR_NULLABLE fetch) {
    if (fetch != nullptr)
        fetch->destroyFn(fetch);
}

uint16_t prFetchStatus(const PrFetch* fetch) {
    return fetch->statusFn(fetch);
}

PrStringView prFetchUrl(const PrFetch* fetch) {
    return fetch->urlFn(fetch);
}

PrFetchResponseType prFetchResponseType(const PrFetch* fetch) {
    if (fetch->responseTypeFn == nullptr)
        return PrFetchResponseType_Basic;
    return fetch->responseTypeFn(fetch);
}

uint32_t prFetchHeaderCount(const PrFetch* fetch) {
    return fetch->headerCountFn(fetch);
}

PrFetchHeader prFetchHeader(const PrFetch* fetch, uint32_t index) {
    PR_ASSERT(index < prFetchHeaderCount(fetch));
    return fetch->headerFn(fetch, index);
}

PrRawString prFetchHeaderCombined(const PrFetch* fetch, PrStringView name) {
    PrRawString combined = prRawStringNull();
    uint32_t count = prFetchHeaderCount(fetch);
    for (uint32_t i = 0; i < count; ++i) {
        PrFetchHeader header = prFetchHeader(fetch, i);
        if (prAsciiEqualsFold(header.name, name))
            appendCombined(&combined, header.value);
    }
    return combined;
}

bool prFetchResponseMimeType(const PrFetch* fetch, PrMimeType* PR_NULLABLE* PR_NONNULL out) {
    PrRawString values = prFetchHeaderCombined(fetch, "content-type");
    bool extracted = prFetchExtractMimeType(prRawStringView(&values), out);
    prRawStringReset(&values);
    return extracted;
}

size_t prFetchRead(PrFetch* fetch, uint8_t* PR_NULLABLE output, size_t capacity) {
    PR_ASSERT(output != nullptr || capacity == 0);
    if (capacity == 0)
        return 0;
    return fetch->readFn(fetch, output, capacity);
}

PrNetError prFetchError(const PrFetch* fetch) {
    return fetch->errorFn(fetch);
}

PrStringView prFetchSentReferrer(const PrFetch* fetch) {
    if (fetch->sentReferrerFn == nullptr)
        return PrStringView{nullptr, 0};
    return fetch->sentReferrerFn(fetch);
}

PrFetchTiming prFetchTiming(const PrFetch* fetch) {
    if (fetch->timingFn == nullptr)
        return PrFetchTiming{};
    return fetch->timingFn(fetch);
}

// ---------------------------------------------------------------------------------------------------------------------
// Whole responses

bool prFetchIsOkStatus(uint16_t status) {
    return status >= 200 && status <= 299;
}

bool prFetchIsRedirectStatus(uint16_t status) {
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

// ---------------------------------------------------------------------------------------------------------------------
// Methods and headers

bool prFetchIsMethod(PrStringView method) {
    return isToken(method);
}

bool prFetchIsForbiddenMethod(PrStringView method) {
    return prAsciiEqualsFold(method, "CONNECT") || prAsciiEqualsFold(method, "TRACE") || prAsciiEqualsFold(method, "TRACK");
}

bool prFetchIsCorsSafelistedMethod(PrStringView method) {
    return method == "GET" || method == "HEAD" || method == "POST";
}

PrStringView prFetchNormalizeMethod(PrStringView method) {
    constexpr PrStringView kNormalized[] = {"DELETE", "GET", "HEAD", "OPTIONS", "POST", "PUT"};
    for (PrStringView normalized : kNormalized) {
        if (prAsciiEqualsFold(method, normalized))
            return normalized;
    }
    return method;
}

bool prFetchIsHeaderName(PrStringView name) {
    return isToken(name);
}

bool prFetchIsHeaderValue(PrStringView value) {
    if (value.size != 0 && (prAsciiIsTabOrSpace(value.data[0]) || prAsciiIsTabOrSpace(value.data[value.size - 1])))
        return false;
    for (size_t i = 0; i < value.size; ++i) {
        char c = value.data[i];
        if (c == '\0' || c == '\n' || c == '\r')
            return false;
    }
    return true;
}

PrStringView prFetchNormalizeHeaderValue(PrStringView value) {
    return stringTrimBy(value, prAsciiIsHttpSpace);
}

bool prFetchIsForbiddenRequestHeader(PrStringView name, PrStringView value) {
    constexpr PrStringView kForbidden[] = {
        "accept-charset", "accept-encoding", "access-control-request-headers", "access-control-request-method",
        "connection", "content-length", "cookie", "cookie2", "date", "dnt", "expect", "host", "keep-alive", "origin",
        "referer", "set-cookie", "te", "trailer", "transfer-encoding", "upgrade", "via",
    };
    for (PrStringView forbidden : kForbidden) {
        if (prAsciiEqualsFold(name, forbidden))
            return true;
    }
    if (prAsciiStartsWithFold(name, "proxy-") || prAsciiStartsWithFold(name, "sec-"))
        return true;
    if (prAsciiEqualsFold(name, "x-http-method") || prAsciiEqualsFold(name, "x-http-method-override") ||
            prAsciiEqualsFold(name, "x-method-override"))
        return anyListItem(value, prFetchIsForbiddenMethod);
    return false;
}

bool prFetchIsForbiddenResponseHeaderName(PrStringView name) {
    return prAsciiEqualsFold(name, "set-cookie") || prAsciiEqualsFold(name, "set-cookie2");
}

bool prFetchIsCorsSafelistedRequestHeader(PrStringView name, PrStringView value) {
    constexpr size_t kSafelistedMaxBytes = 128;
    if (value.size > kSafelistedMaxBytes)
        return false;
    if (prAsciiEqualsFold(name, "accept"))
        return !hasUnsafeHeaderByte(value);
    if (prAsciiEqualsFold(name, "accept-language") || prAsciiEqualsFold(name, "content-language")) {
        for (size_t i = 0; i < value.size; ++i) {
            char c = value.data[i];
            if (!prAsciiIsDigit(c) && !prAsciiIsLetter(c) && c != ' ' && c != '*' && c != ',' && c != '-' && c != '.' &&
                    c != ';' && c != '=')
                return false;
        }
        return true;
    }
    if (prAsciiEqualsFold(name, "content-type")) {
        if (hasUnsafeHeaderByte(value))
            return false;
        PrStringView essence = prMimeTypeEssenceFromString(value);
        return prAsciiEqualsFold(essence, "application/x-www-form-urlencoded") ||
            prAsciiEqualsFold(essence, "multipart/form-data") || prAsciiEqualsFold(essence, "text/plain");
    }
    if (prAsciiEqualsFold(name, "range"))
        return isSimpleRange(value);
    return false;
}

bool prFetchIsNoCorsSafelistedRequestHeaderName(PrStringView name) {
    return prAsciiEqualsFold(name, "accept") || prAsciiEqualsFold(name, "accept-language") ||
        prAsciiEqualsFold(name, "content-language") || prAsciiEqualsFold(name, "content-type");
}

PrFetchHeaderList* prFetchHeaderListCreate(void) {
    return allocZeroed<PrFetchHeaderList>();
}

void prFetchHeaderListDestroy(PrFetchHeaderList* PR_NULLABLE headers) {
    if (headers == nullptr)
        return;
    prFetchHeaderListClear(headers);
    headers->names.reset();
    headers->values.reset();
    headers->views.reset();
    prMemoryFree(headers);
}

void prFetchHeaderListAdd(PrFetchHeaderList* headers, PrStringView name, PrStringView value) {
    const PrRawString* names = headers->names.data;
    const PrRawString* values = headers->values.data;
    headers->names.push(prRawStringCopy(name));
    headers->values.push(prRawStringCopy(value));
    // A short string is stored inline in its PrRawString, so all the views must be rebuilt when the arrays move.
    if (headers->names.data != names || headers->values.data != values) {
        headers->views.clear();
        for (uint32_t i = 0; i + 1 < headers->names.count; ++i)
            headers->views.push(PrFetchHeader{
                prRawStringView(&headers->names.data[i]),
                prRawStringView(&headers->values.data[i]),
            });
    }
    headers->views.push(PrFetchHeader{
        prRawStringView(&headers->names.last()),
        prRawStringView(&headers->values.last()),
    });
}

void prFetchHeaderListAppend(PrFetchHeaderList* headers, const PrFetchHeader* PR_NULLABLE items, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i)
        prFetchHeaderListAdd(headers, items[i].name, items[i].value);
}

void prFetchHeaderListRemove(PrFetchHeaderList* headers, PrStringView name) {
    uint32_t kept = 0;
    for (uint32_t i = 0; i < headers->names.count; ++i) {
        if (prAsciiEqualsFold(prRawStringView(&headers->names.data[i]), name)) {
            prRawStringReset(&headers->names.data[i]);
            prRawStringReset(&headers->values.data[i]);
            continue;
        }
        headers->names.data[kept] = headers->names.data[i];
        headers->values.data[kept] = headers->values.data[i];
        ++kept;
    }
    headers->names.count = kept;
    headers->values.count = kept;
    // A short string is stored inline in its PrRawString, so the views follow the strings to their new places.
    headers->views.clear();
    for (uint32_t i = 0; i < kept; ++i)
        headers->views.push(PrFetchHeader{
            prRawStringView(&headers->names.data[i]),
            prRawStringView(&headers->values.data[i]),
        });
}

void prFetchHeaderListClear(PrFetchHeaderList* headers) {
    for (uint32_t i = 0; i < headers->names.count; ++i) {
        prRawStringReset(&headers->names.data[i]);
        prRawStringReset(&headers->values.data[i]);
    }
    headers->names.clear();
    headers->values.clear();
    headers->views.clear();
}

uint32_t prFetchHeaderListCount(const PrFetchHeaderList* headers) {
    return headers->views.count;
}

const PrFetchHeader* PR_NULLABLE prFetchHeaderListItems(const PrFetchHeaderList* headers) {
    return headers->views.data;
}

PrStringView prFetchHeaderListFind(const PrFetchHeaderList* headers, PrStringView name) {
    for (const PrFetchHeader& header : headers->views) {
        if (prAsciiEqualsFold(header.name, name))
            return header.value;
    }
    return PrStringView{nullptr, 0};
}

PrRawString prFetchHeaderListCombined(const PrFetchHeader* PR_NULLABLE headers, uint32_t count, PrStringView name) {
    PR_ASSERT(headers != nullptr || count == 0);
    PrRawString combined = prRawStringNull();
    for (uint32_t i = 0; i < count; ++i) {
        if (prAsciiEqualsFold(headers[i].name, name))
            appendCombined(&combined, headers[i].value);
    }
    return combined;
}

bool prFetchExtractMimeType(PrStringView values, PrMimeType* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    if (values.data == nullptr)
        return false;
    // The charset of the preceding values with the same essence, if `hasCharset` is true.
    PrTextBuffer charset{};
    bool hasCharset = false;
    for (size_t at = 0; at <= values.size;) {
        PrMimeType* type = nullptr;
        if (!prMimeTypeCreate(nextHeaderValue(values, &at), &type) || prMimeTypeEssence(type) == "*/*") {
            prMimeTypeDestroy(type);
            continue;
        }
        PrStringView named{nullptr, 0};
        bool names = prMimeTypeParameter(type, "charset", &named);
        if (*out == nullptr || prMimeTypeEssence(type) != prMimeTypeEssence(*out)) {
            prTextBufferClear(&charset);
            prTextBufferAppend(&charset, named);
            hasCharset = names;
        } else if (!names && hasCharset) {
            prMimeTypeSetParameter(type, "charset", prTextBufferView(&charset));
        }
        prMimeTypeDestroy(*out);
        *out = type;
    }
    prTextBufferReset(&charset);
    return *out != nullptr;
}

bool prFetchSchemeIsLocal(PrStringView scheme) {
    return scheme == "about" || scheme == "blob" || scheme == "data";
}

bool prFetchSchemeIsFetch(PrStringView scheme) {
    return prFetchSchemeIsLocal(scheme) || scheme == "file" || scheme == "http" || scheme == "https";
}

bool prFetchIsNoSniff(PrStringView value) {
    if (value.data == nullptr)
        return false;
    size_t at = 0;
    return prAsciiEqualsFold(nextHeaderValue(value, &at), "nosniff");
}

bool prFetchIsBlockedByMimeType(PrFetchDestination destination, const PrMimeType* PR_NULLABLE type, bool noSniff) {
    bool script = destination == PrFetchDestination_Script;
    if (!script && destination != PrFetchDestination_Style)
        return false;
    PrStringView essence = type != nullptr ? prMimeTypeEssence(type) : PrStringView{nullptr, 0};
    if (script && type != nullptr && (prStringStartsWith(essence, "audio/") || prStringStartsWith(essence, "image/") ||
            prStringStartsWith(essence, "video/") || essence == "text/csv"))
        return true;
    if (!noSniff)
        return false;
    return script ? type == nullptr || !prMimeTypeIsJavaScript(essence) : type == nullptr || essence != "text/css";
}

bool prFetchIsNoCorsSafelistedRequestHeader(PrStringView name, PrStringView value) {
    return prFetchIsNoCorsSafelistedRequestHeaderName(name) && prFetchIsCorsSafelistedRequestHeader(name, value);
}

bool prFetchIsCorsExposedHeader(PrStringView name, PrStringView exposed, PrFetchCredentials credentials) {
    constexpr PrStringView kSafelisted[] = {
        "cache-control", "content-language", "content-length", "content-type", "expires", "last-modified", "pragma",
    };
    for (PrStringView safelisted : kSafelisted) {
        if (prAsciiEqualsFold(name, safelisted))
            return true;
    }
    if (prFetchIsForbiddenResponseHeaderName(name))
        return false;
    return anyListItem(exposed, [&](PrStringView item) {
        return prAsciiEqualsFold(item, name) || (item == "*" && credentials != PrFetchCredentials_Include);
    });
}
