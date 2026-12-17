// The built-in fetcher (fetch_builtin.h).

#include "pr/fetch_builtin.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/assert.h"
#include "pr/atomic.h"
#include "pr/fetch_backend.h"
#include "pr/fetch_blob.h"
#include "pr/file.h"
#include "pr/mem.h"
#include "pr/mime_format.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/time.h"
#include "pr/url.h"
#include "pr/url_data.h"
#include "pr/url_percent.h"

#include "fetch/backends/builtin/src/fetch_cache.h"

namespace pr_impl {

namespace {

// The most body bytes that a fetch holds that arrived and were not read. While it holds this many, it reads no more of
// its exchange's content.
constexpr uint32_t kBodyMaxBytes = 256 * 1024;

// The bytes that one read from an exchange takes at most, and that one decode writes at most.
constexpr uint32_t kChunkBytes = 16 * 1024;

// The most redirects that a fetch follows (fetch/#http-redirect-fetch).
constexpr uint32_t kMaxRedirects = 20;

// The largest body that the cache stores. A larger one is fetched and not stored.
constexpr uint32_t kCacheMaxBodyBytes = 64 * 1024 * 1024;

struct BuiltinFetcher : PrFetchNetwork {
    PrNet* net;                    // the network whose loop runs the fetches' callbacks
    const PrClock* clock;          // the clock that the fetches' moments are measured on, and the cache's dates read
    PrFetchBlobStore* blobStore;   // the blob URLs that the fetcher answers
    PrHttp* PR_NULLABLE http;
    PrFileSystem* PR_NULLABLE fs;  // the file system of file: URLs
    const PrCompressCodecSet* PR_NULLABLE compress;
    PrStorage* PR_NULLABLE cache;
    PrRawString userAgent;         // the default User-Agent value
    Atomic<uint32_t> fetches;      // the fetches that exist (prFetchNetworkFetchCount), which any thread may read
};

enum {
    FetchState_Starting,        // waiting for the task that starts it
    FetchState_Waiting,         // waiting for a response
    FetchState_Body,
    FetchState_Done,
    FetchState_Failed,
};
typedef uint8_t FetchState;

// Appends views of the list's headers to `out`, as headers of the fetch API or of the HTTP request that a fetch sends,
// which both hold a name and a value.
template <typename Header>
void headersView(const PrFetchHeaderList* list, RawArray<Header>* out) {
    for (uint32_t i = 0; i < prFetchHeaderListCount(list); ++i)
        out->push(Header{prFetchHeaderListItems(list)[i].name, prFetchHeaderListItems(list)[i].value});
}

// A fetch. The memory outlives the fetch's destruction while `holds` is not zero: while one of its handlers runs, which
// a client may destroy it from, and while a task that it posted waits.
struct BuiltinFetch : PrFetch {
    BuiltinFetcher* fetcher;         // the fetcher that made the fetch
    uint32_t holds;
    bool dead;
    PrFetchFn PR_NULLABLE event;
    void* PR_NULLABLE context;
    FetchState state;
    PrRawString url;               // the URL being fetched, without its fragment
    PrRawString method;
    PrFetchHeaderList* requestHeaders;  // the request's own headers
    PrFetchHeaderList* sent;            // headers of the last request sent, including the fetcher's
    PrRawString body;
    PrFetchDestination destination;
    PrFetchMode mode;
    PrFetchCredentials credentials;
    PrFetchRedirect redirect;
    uint32_t redirects;
    PrHttpExchange* PR_NULLABLE exchange;
    bool local;                 // true for a data:, file: or about: URL, which the fetcher answers itself

    // What Fetch decides above HTTP: the request's serialized origin, which is "null" for an opaque origin, and its
    // tainted origin flag (fetch/#concept-request-tainted-origin); the referrer that the next request sends, which is
    // the null string for none; and the response tainting (fetch/#concept-request-response-tainting).
    PrRawString origin;
    PrRawString authorization;            // what the URL's credentials give it (PrFetchRequestDesc), or the null string
    bool authenticating;                  // the request is sent again with `authorization`, after a 401
    bool taintedOrigin;
    PrRawString referrer;
    PrFetchReferrerPolicy referrerPolicy;
    PrFetchResponseType tainting;
    PrFetchEmbedderPolicy embedderPolicy; // the embedder policy of the request's client
    bool preflighting;                    // true while the exchange is the CORS preflight (fetch/#cors-preflight-fetch)

    // The response: its type, status and headers, and its body as it arrives.
    PrFetchResponseType type;
    uint16_t status;
    PrFetchHeaderList* response;
    PrCompressDecoder* PR_NULLABLE decoder;
    RawArray<uint8_t> content;     // body bytes that arrived, from `contentStart`
    uint32_t contentStart;
    bool exchangeEnded;         // true once the exchange's content ended, with bytes of it still unread
    bool stalled;               // true while the body holds as much as it may, and the exchange holds the rest
    bool resumePosted;
    PrNetError error;

    // The cache's part: the record that a stale entry was read from while the request revalidates it, when the request
    // was sent, and a copy of the body that the cache stores once it ends.
    PrStorageRecord revalidated;
    PrTimeSystem requested;
    bool storing;
    RawArray<uint8_t> stored;

    PrFetchTiming timing;

    // The blob that a blob URL named when the fetch was created (fetch/#scheme-fetch), or null.
    const PrFetchBlob* PR_NULLABLE blob;
};

void freeFetch(BuiltinFetch* fetch) {
    prFetchBlobRelease(fetch->blob);
    prRawStringReset(&fetch->url);
    prRawStringReset(&fetch->method);
    prFetchHeaderListDestroy(fetch->requestHeaders);
    prFetchHeaderListDestroy(fetch->sent);
    prFetchHeaderListDestroy(fetch->response);
    prRawStringReset(&fetch->body);
    prRawStringReset(&fetch->origin);
    prRawStringReset(&fetch->authorization);
    prRawStringReset(&fetch->referrer);
    fetch->content.reset();
    fetch->stored.reset();
    prMemoryFree(fetch);
}

void release(BuiltinFetch* fetch) {
    PR_ASSERT(fetch->holds != 0);
    if (--fetch->holds == 0 && fetch->dead)
        freeFetch(fetch);
}

BuiltinFetcher* fetcherOf(BuiltinFetch* fetch) {
    return static_cast<BuiltinFetcher*>(fetch->fetcher);
}

// Returns the time on the clock of the fetch's fetcher, which its moments are measured on.
PrClockTime nowOf(BuiltinFetch* fetch) {
    return prClockNow(fetcherOf(fetch)->clock);
}

void deliver(BuiltinFetch* fetch, PrFetchEvent event) {
    PrClockTime now = nowOf(fetch);
    if (event == PrFetchEvent_Response) {
        // An answer that no exchange received, as the cache's or a local one is, starts here.
        if (prClockTimeIsNone(fetch->timing.requestStart))
            fetch->timing.requestStart = now;
        if (prClockTimeIsNone(fetch->timing.responseStart))
            fetch->timing.responseStart = now;
    } else if (event == PrFetchEvent_End || event == PrFetchEvent_Fail) {
        fetch->timing.endTime = now;
    }
    if (!fetch->dead && fetch->event != nullptr)
        fetch->event(fetch->context, fetch, event);
}

void dropRevalidated(BuiltinFetch* fetch) {
    if (fetch->revalidated.handle != nullptr)
        prStorageRecordRelease(fetcherOf(fetch)->cache, &fetch->revalidated);
}

void dropExchange(BuiltinFetch* fetch) {
    prHttpExchangeDestroy(fetch->exchange);
    fetch->exchange = nullptr;
    prCompressDecoderDestroy(fetch->decoder);
    fetch->decoder = nullptr;
}

void fail(BuiltinFetch* fetch, PrNetError error) {
    if (fetch->state == FetchState_Failed || fetch->state == FetchState_Done)
        return;
    fetch->state = FetchState_Failed;
    fetch->error = error;
    fetch->storing = false;
    dropExchange(fetch);
    dropRevalidated(fetch);
    deliver(fetch, PrFetchEvent_Fail);
}

// The Accept that a request for `destination` sends if it has none (fetch/#fetching).
PrStringView acceptOf(PrFetchDestination destination) {
    switch (destination) {
        case PrFetchDestination_Document:
        case PrFetchDestination_Frame:
        case PrFetchDestination_Iframe:
            return "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8";
        case PrFetchDestination_Image:
            return "image/png,image/svg+xml,image/*;q=0.8,*/*;q=0.5";
        case PrFetchDestination_Style:
            return "text/css,*/*;q=0.1";
        case PrFetchDestination_Json:
            return "application/json,*/*;q=0.5";
        default:
            return "*/*";
    }
}

// Returns true if the fetch's method is one that rfc 9110 section 9.2.1 calls safe.
bool isSafe(const BuiltinFetch* fetch) {
    PrStringView method = prRawStringView(&fetch->method);
    return method == "GET" || method == "HEAD" || method == "OPTIONS" || method == "TRACE";
}

// Returns true if two serialized origins are the same origin (html/#same-origin). An opaque origin, which serializes as
// "null", is the same as no other.
bool isSameOrigin(PrStringView a, PrStringView b) {
    return a == b && a != "null";
}

// Returns true if the URL's origin is the request's origin, apart from its tainted origin flag.
bool isSameOriginAs(const BuiltinFetch* fetch, const PrUrl* url) {
    PrRawString origin = prUrlOrigin(url);
    bool same = isSameOrigin(prRawStringView(&origin), prRawStringView(&fetch->origin));
    prRawStringReset(&origin);
    return same;
}

// The request's origin as its Origin header and the CORS check serialize it (fetch/#serializing-a-request-origin).
PrStringView serializedOrigin(const BuiltinFetch* fetch) {
    return fetch->taintedOrigin ? PrStringView{"null"} : prRawStringView(&fetch->origin);
}

// Return the URL as a referrer sends it (referrer-policy/#strip-url): without its credentials and fragment, or as its
// origin alone. Each returns the null string for a URL whose scheme is local.
PrRawString strippedUrl(const PrUrl* url) {
    if (prFetchSchemeIsLocal(prUrlScheme(url)))
        return prRawStringNull();
    PrUrl* copy = prUrlClone(url);
    prUrlSetComponent(copy, PrUrlComponent_Username, "");
    prUrlSetComponent(copy, PrUrlComponent_Password, "");
    PrRawString text = prUrlSerialize(copy, PrUrlSerialization_ExcludeFragment);
    prUrlDestroy(copy);
    return text;
}

PrRawString strippedOrigin(const PrUrl* url) {
    if (prFetchSchemeIsLocal(prUrlScheme(url)))
        return prRawStringNull();
    PrRawString origin = prUrlOrigin(url);
    prRawStringAppend(&origin, "/");
    return origin;
}

// The longest referrer that a request sends whole. A longer one is sent as its origin
// (referrer-policy/#determine-requests-referrer).
constexpr size_t kReferrerMaxBytes = 4096;

// Recomputes the referrer that the request sends to `current`, its current URL, from the referrer that it sent before
// (referrer-policy/#determine-requests-referrer). A redirect recomputes it for the URL that it leads to.
void determineReferrer(BuiltinFetch* fetch, const PrUrl* current) {
    if (prRawStringIsNull(&fetch->referrer))
        return;
    PrUrl* source = nullptr;
    if (prUrlCreate(prRawStringView(&fetch->referrer), nullptr, PrCharset_Utf8, &source) != PrStatus_Ok) {
        prRawStringReset(&fetch->referrer);
        return;
    }
    PrRawString whole = strippedUrl(source);
    PrRawString origin = strippedOrigin(source);
    if (prRawStringView(&whole).size > kReferrerMaxBytes)
        prRawStringReplace(&whole, prRawStringView(&origin));
    PrRawString sourceOrigin = prUrlOrigin(source);
    PrRawString currentOrigin = prUrlOrigin(current);
    bool same = isSameOrigin(prRawStringView(&sourceOrigin), prRawStringView(&currentOrigin));
    bool downgrade = prUrlIsPotentiallyTrustworthy(source) && !prUrlIsPotentiallyTrustworthy(current);
    prRawStringReset(&sourceOrigin);
    prRawStringReset(&currentOrigin);
    prUrlDestroy(source);
    const PrRawString* chosen = nullptr;
    switch (fetch->referrerPolicy) {
        case PrFetchReferrerPolicy_NoReferrer:
            break;
        case PrFetchReferrerPolicy_NoReferrerWhenDowngrade:
            chosen = downgrade ? nullptr : &whole;
            break;
        case PrFetchReferrerPolicy_SameOrigin:
            chosen = same ? &whole : nullptr;
            break;
        case PrFetchReferrerPolicy_Origin:
            chosen = &origin;
            break;
        case PrFetchReferrerPolicy_StrictOrigin:
            chosen = downgrade ? nullptr : &origin;
            break;
        case PrFetchReferrerPolicy_OriginWhenCrossOrigin:
            chosen = same ? &whole : &origin;
            break;
        case PrFetchReferrerPolicy_Default:
        case PrFetchReferrerPolicy_StrictOriginWhenCrossOrigin:
            chosen = same ? &whole : downgrade ? nullptr : &origin;
            break;
        case PrFetchReferrerPolicy_UnsafeUrl:
            chosen = &whole;
            break;
    }
    if (chosen != nullptr && !prRawStringIsNull(chosen))
        prRawStringReplace(&fetch->referrer, prRawStringView(chosen));
    else
        prRawStringReset(&fetch->referrer);
    prRawStringReset(&whole);
    prRawStringReset(&origin);
}

// Adds the Origin header that the request sends to `current`, its current URL, if it sends one
// (fetch/#append-a-request-origin-header). A CORS request always sends it. Any other request sends it with a method
// other than GET and HEAD, as "null" if its referrer policy withholds its origin.
void appendOriginHeader(BuiltinFetch* fetch, const PrUrl* current) {
    PrStringView origin = serializedOrigin(fetch);
    PrStringView method = prRawStringView(&fetch->method);
    if (fetch->tainting != PrFetchResponseType_Cors) {
        if (method == "GET" || method == "HEAD")
            return;
        if (fetch->mode != PrFetchMode_Cors) {
            switch (fetch->referrerPolicy) {
                case PrFetchReferrerPolicy_NoReferrer:
                    origin = "null";
                    break;
                case PrFetchReferrerPolicy_Default:
                case PrFetchReferrerPolicy_NoReferrerWhenDowngrade:
                case PrFetchReferrerPolicy_StrictOrigin:
                case PrFetchReferrerPolicy_StrictOriginWhenCrossOrigin:
                    if (prStringStartsWith(origin, "https:") && prUrlScheme(current) != "https")
                        origin = "null";
                    break;
                case PrFetchReferrerPolicy_SameOrigin:
                    if (!isSameOriginAs(fetch, current))
                        origin = "null";
                    break;
                case PrFetchReferrerPolicy_Origin:
                case PrFetchReferrerPolicy_OriginWhenCrossOrigin:
                case PrFetchReferrerPolicy_UnsafeUrl:
                    break;
            }
        }
    }
    prFetchHeaderListAdd(fetch->sent, "Origin", origin);
}

// Appends to `out` the names of the request's own headers that a request to another origin may send only after a
// preflight (fetch/#cors-unsafe-request-header-names), lowercased, sorted and without repeats.
void unsafeHeaderNames(const PrFetchHeaderList* headers, RawArray<PrRawString>* out) {
    // The most bytes of safelisted values that a request sends without a preflight.
    constexpr size_t kSafelistMaxBytes = 1024;
    RawArray<uint32_t> unsafe{};
    RawArray<uint32_t> safelisted{};
    size_t safelistedBytes = 0;
    for (uint32_t i = 0; i < prFetchHeaderListCount(headers); ++i) {
        PrStringView value = prFetchHeaderListItems(headers)[i].value;
        if (prFetchIsCorsSafelistedRequestHeader(prFetchHeaderListItems(headers)[i].name, value)) {
            safelisted.push(i);
            safelistedBytes += value.size;
        } else {
            unsafe.push(i);
        }
    }
    if (safelistedBytes > kSafelistMaxBytes)
        unsafe.append(safelisted.span());
    for (uint32_t k = 0; k < unsafe.count; ++k) {
        PrRawString name = prRawStringCopy(prFetchHeaderListItems(headers)[unsafe.data[k]].name);
        prAsciiLowerText(const_cast<char*>(prRawStringView(&name).data), prRawStringView(&name).size);
        uint32_t at = 0;
        while (at < out->count && prStringCompare(prRawStringView(&out->data[at]), prRawStringView(&name)) < 0)
            ++at;
        if (at < out->count && prRawStringView(&out->data[at]) == prRawStringView(&name)) {
            prRawStringReset(&name);
            continue;
        }
        out->insert(at, name);
    }
    unsafe.reset();
    safelisted.reset();
}

// Returns true if the request to another origin needs a preflight (fetch/#main-fetch).
bool needsPreflight(const BuiltinFetch* fetch) {
    if (!prFetchIsCorsSafelistedMethod(prRawStringView(&fetch->method)))
        return true;
    RawArray<PrRawString> names{};
    unsafeHeaderNames(fetch->requestHeaders, &names);
    bool unsafe = names.count != 0;
    for (uint32_t i = 0; i < names.count; ++i)
        prRawStringReset(&names.data[i]);
    names.reset();
    return unsafe;
}

// Appends to `out` each token of the comma-separated values of the headers named `name`
// (fetch/#extract-header-list-values). Returns false if a value is not a token.
bool headerTokens(const PrFetchHeaderList* list, PrStringView name, RawArray<PrStringView>* out) {
    for (uint32_t i = 0; i < prFetchHeaderListCount(list); ++i) {
        if (!prAsciiEqualsFold(prFetchHeaderListItems(list)[i].name, name))
            continue;
        PrStringView value = prFetchHeaderListItems(list)[i].value;
        size_t start = 0;
        while (start <= value.size) {
            size_t end = start;
            while (end < value.size && value.data[end] != ',')
                ++end;
            PrStringView item = prStringTrim(prStringSlice(value, start, end - start));
            for (size_t k = 0; k < item.size; ++k) {
                if (!prAsciiIsHttpToken(item.data[k]))
                    return false;
            }
            if (item.size != 0)
                out->push(item);
            start = end + 1;
        }
    }
    return true;
}

// Appends `bytes` to the body, decoded if the response has a content coding, and to the cache's copy. Returns false if
// they do not decode.
bool appendBody(BuiltinFetch* fetch, PrByteView bytes, bool final) {
    fetch->timing.encodedBodySize += bytes.size;
    if (fetch->contentStart != 0 && fetch->contentStart == fetch->content.count) {
        fetch->content.clear();
        fetch->contentStart = 0;
    }
    uint32_t before = fetch->content.count;
    bool decoded = true;
    if (fetch->decoder == nullptr) {
        fetch->content.append(bytes.data, uint32_t(bytes.size));
    } else {
        for (;;) {
            uint32_t at = fetch->content.count;
            fetch->content.resize(at + kChunkBytes);
            PrCompressRead read{};
            PrStatus status = prCompressDecoderRead(fetch->decoder, bytes, final, fetch->content.data + at, kChunkBytes, &read);
            fetch->content.resize(at + uint32_t(read.written));
            if (status != PrStatus_Ok) {
                decoded = false;
                break;
            }
            bytes.data = bytes.data != nullptr ? bytes.data + read.consumed : nullptr;
            bytes.size -= read.consumed;
            if (read.progress == PrCompressProgress_Done)
                break;
            if (read.progress == PrCompressProgress_Input && bytes.size == 0) {
                decoded = !final;
                break;
            }
        }
    }
    uint32_t added = fetch->content.count - before;
    fetch->timing.decodedBodySize += added;
    if (fetch->storing) {
        if (fetch->stored.count + added > kCacheMaxBodyBytes) {
            fetch->storing = false;
            fetch->stored.reset();
        } else {
            fetch->stored.append(fetch->content.data + before, added);
        }
    }
    return decoded;
}

// Stores the response as the cache keeps it, at the fetch's URL, with `body`.
void store(BuiltinFetch* fetch, PrByteView body) {
    BuiltinFetcher* fetcher = fetcherOf(fetch);
    FetchCachedResponse response{};
    response.status = fetch->status;
    response.requested = fetch->requested;
    response.received = prClockSystemNow(fetcherOf(fetch)->clock);
    for (uint32_t i = 0; i < prFetchHeaderListCount(fetch->response); ++i) {
        PrStringView name = prFetchHeaderListItems(fetch->response)[i].name;
        // The body is stored decoded, so the headers that describe its encoding on the wire do not apply to it.
        if (prAsciiEqualsFold(name, "content-encoding") || prAsciiEqualsFold(name, "content-length") ||
                prAsciiEqualsFold(name, "transfer-encoding"))
            continue;
        response.headers.push(PrFetchHeader{name, prFetchHeaderListItems(fetch->response)[i].value});
    }
    PrStringView vary = prFetchHeaderListFind(fetch->response, "vary");
    size_t start = 0;
    while (vary.data != nullptr && start <= vary.size) {
        size_t end = start;
        while (end < vary.size && vary.data[end] != ',')
            ++end;
        PrStringView name = prStringTrim(prStringSlice(vary, start, end - start));
        if (name.size != 0)
            response.varied.push(PrFetchHeader{name, prFetchHeaderListFind(fetch->sent, name)});
        start = end + 1;
    }
    response.body = body;
    PrTextBuffer record{};
    fetchCacheWrite(&response, &record);
    PrStringView bytes = prTextBufferView(&record);
    prStorageWrite(fetcher->cache, prRawStringView(&fetch->url), prStringBytes(bytes), kPrStorageNeverExpires);
    prTextBufferReset(&record);
    fetchCachedResponseReset(&response);
}

// Reads the exchange's content into the body while the fetch has room. Delivers Readable for what arrived, then End
// once the content ended and every byte of it has been taken.
void drain(BuiltinFetch* fetch) {
    bool waiting = fetch->content.count > fetch->contentStart;
    uint32_t before = fetch->content.count - fetch->contentStart;
    uint8_t chunk[kChunkBytes];
    bool emptied = false;
    fetch->stalled = false;
    for (;;) {
        if (fetch->content.count - fetch->contentStart >= kBodyMaxBytes) {
            fetch->stalled = true;
            break;
        }
        size_t got = prHttpExchangeRead(fetch->exchange, chunk, sizeof(chunk));
        if (got == 0) {
            emptied = true;
            break;
        }
        if (!appendBody(fetch, PrByteView{chunk, got}, false)) {
            fail(fetch, PrNetError_Protocol);
            return;
        }
    }
    bool ended = fetch->exchangeEnded && emptied;
    if (ended && fetch->decoder != nullptr && !appendBody(fetch, PrByteView{nullptr, 0}, true)) {
        fail(fetch, PrNetError_Protocol);
        return;
    }
    if (fetch->content.count - fetch->contentStart > before && !waiting)
        deliver(fetch, PrFetchEvent_Readable);
    if (ended && !fetch->dead && fetch->state == FetchState_Body) {
        fetch->state = FetchState_Done;
        prCompressDecoderDestroy(fetch->decoder);
        fetch->decoder = nullptr;
        if (fetch->storing) {
            fetch->storing = false;
            store(fetch, PrByteView{fetch->stored.data, fetch->stored.count});
            fetch->stored.reset();
        }
        deliver(fetch, PrFetchEvent_End);
    }
}

void exchangeEvent(void* PR_NULLABLE context, PrHttpExchange* exchange, PrHttpEvent event);
void fetchCurrent(BuiltinFetch* fetch);

// Follows the redirect that the response is (fetch/#http-redirect-fetch). Returns false if the response is to be
// received as it is.
bool followRedirect(BuiltinFetch* fetch) {
    PrStringView location = prFetchHeaderListFind(fetch->response, "location");
    if (!prFetchIsRedirectStatus(fetch->status) || location.data == nullptr ||
            fetch->redirect == PrFetchRedirect_Manual)
        return false;
    if (fetch->redirect == PrFetchRedirect_Error || fetch->redirects == kMaxRedirects) {
        fail(fetch, PrNetError_Protocol);
        return true;
    }
    PrUrl* base = nullptr;
    PrUrl* next = nullptr;
    prUrlCreate(prRawStringView(&fetch->url), nullptr, PrCharset_Utf8, &base);
    PrStatus parsed = prUrlCreate(location, base, PrCharset_Utf8, &next);
    if (parsed != PrStatus_Ok || (prUrlScheme(next) != "http" && prUrlScheme(next) != "https")) {
        prUrlDestroy(base);
        prUrlDestroy(next);
        fail(fetch, PrNetError_Protocol);
        return true;
    }
    // A CORS request is not redirected to a URL with credentials, unless it stays at its own origin
    // (fetch/#http-redirect-fetch).
    PrRawString baseOrigin = prUrlOrigin(base);
    PrRawString nextOrigin = prUrlOrigin(next);
    bool credentialed = prUrlUsername(next).size != 0 || prUrlPassword(next).size != 0;
    bool blocked = fetch->mode == PrFetchMode_Cors && credentialed && (fetch->tainting == PrFetchResponseType_Cors ||
        !isSameOrigin(prRawStringView(&nextOrigin), prRawStringView(&fetch->origin)));
    // A redirect from another origin to a third taints the request's origin.
    if (!isSameOrigin(prRawStringView(&nextOrigin), prRawStringView(&baseOrigin)) &&
            !isSameOrigin(prRawStringView(&fetch->origin), prRawStringView(&baseOrigin)))
        fetch->taintedOrigin = true;
    bool crossOrigin = !isSameOrigin(prRawStringView(&nextOrigin), prRawStringView(&baseOrigin));
    fetch->timing.crossOriginRedirect = fetch->timing.crossOriginRedirect || crossOrigin;
    // The credentials go no further than the URL that they were given for: the URL's, which a 401 there asked for, at
    // no other URL, and the request's own Authorization at no other origin, which is a CORS non-wildcard request-header
    // name (fetch/#http-redirect-fetch).
    fetch->authenticating = false;
    if (crossOrigin)
        prFetchHeaderListRemove(fetch->requestHeaders, "authorization");
    prRawStringReset(&baseOrigin);
    prRawStringReset(&nextOrigin);
    prUrlDestroy(base);
    if (blocked) {
        prUrlDestroy(next);
        fail(fetch, PrNetError_Blocked);
        return true;
    }
    deliver(fetch, PrFetchEvent_Redirect);
    if (fetch->dead) {
        prUrlDestroy(next);
        return true;
    }
    ++fetch->redirects;
    PrClockTime now = nowOf(fetch);
    fetch->timing.redirectCount = fetch->redirects;
    if (prClockTimeIsNone(fetch->timing.redirectStart))
        fetch->timing.redirectStart = fetch->timing.startTime;
    fetch->timing.redirectEnd = now;
    fetch->timing.postRedirectStart = now;
    fetch->timing.requestStart = prClockTimeNone();
    fetch->timing.responseStart = prClockTimeNone();
    fetch->timing.cacheState = PrFetchCacheState_None;
    prRawStringReset(&fetch->url);
    fetch->url = prUrlSerialize(next, PrUrlSerialization_ExcludeFragment);
    prUrlDestroy(next);
    // A 303, or a 301 or 302 of a POST, is followed with a GET and no body.
    PrStringView method = prRawStringView(&fetch->method);
    if ((fetch->status == 303 && method != "GET" && method != "HEAD") ||
            ((fetch->status == 301 || fetch->status == 302) && method == "POST")) {
        prRawStringReplace(&fetch->method, "GET");
        prRawStringReset(&fetch->body);
    }
    dropExchange(fetch);
    prFetchHeaderListClear(fetch->response);
    fetch->status = 0;
    fetchCurrent(fetch);
    return true;
}

// Returns the type of the response that the fetch received, as its tainting and redirect mode make it.
PrFetchResponseType typeOf(const BuiltinFetch* fetch) {
    if (prFetchIsRedirectStatus(fetch->status) && fetch->redirect == PrFetchRedirect_Manual &&
            fetch->mode != PrFetchMode_Navigate)
        return PrFetchResponseType_OpaqueRedirect;
    return fetch->tainting;
}

// Returns true if the response passes the TAO check (fetch/#concept-tao-check).
bool passesTimingAllow(const BuiltinFetch* fetch) {
    if (!fetch->timing.timingAllowPassed)
        return false;
    for (uint32_t i = 0; i < prFetchHeaderListCount(fetch->response); ++i) {
        if (!prAsciiEqualsFold(prFetchHeaderListItems(fetch->response)[i].name, "timing-allow-origin"))
            continue;
        PrStringView values = prFetchHeaderListItems(fetch->response)[i].value;
        size_t start = 0;
        while (start <= values.size) {
            size_t end = start;
            while (end < values.size && values.data[end] != ',')
                ++end;
            PrStringView value = prStringTrim(prStringSlice(values, start, end - start));
            if (value == "*" || value == serializedOrigin(fetch))
                return true;
            start = end + 1;
        }
    }
    if (fetch->mode == PrFetchMode_Navigate) {
        PrUrl* current = nullptr;
        prUrlCreate(prRawStringView(&fetch->url), nullptr, PrCharset_Utf8, &current);
        bool same = current != nullptr && isSameOriginAs(fetch, current);
        prUrlDestroy(current);
        if (!same)
            return false;
    }
    return fetch->tainting == PrFetchResponseType_Basic;
}

// Returns true if the response may be delivered (prFetchAdmitsResponse). Otherwise the fetch fails.
bool admits(BuiltinFetch* fetch) {
    fetch->timing.timingAllowPassed = passesTimingAllow(fetch);
    PrFetchResponseCheck check{
        .url = prRawStringView(&fetch->url),
        .headers = prFetchHeaderListItems(fetch->response),
        .headerCount = prFetchHeaderListCount(fetch->response),
        .origin = prRawStringView(&fetch->origin),
        .corsOrigin = serializedOrigin(fetch),
        .destination = fetch->destination,
        .credentials = fetch->credentials,
        .embedderPolicy = fetch->embedderPolicy,
        .tainting = fetch->tainting,
        .includesCredentials =
            prFetchIncludesCredentials(fetch->credentials, fetch->mode, fetch->embedderPolicy, fetch->tainting),
        .redirectFollowed = prFetchIsRedirectStatus(fetch->status) && fetch->redirect != PrFetchRedirect_Manual,
    };
    bool allowed = prFetchAdmitsResponse(&check);
    if (!allowed)
        fail(fetch, PrNetError_Blocked);
    return allowed;
}

// Answers the request with the cached response `entry`, whose bytes the cache holds until this returns.
void answerFromCache(BuiltinFetch* fetch, const FetchCachedResponse* entry) {
    fetch->status = entry->status;
    prFetchHeaderListClear(fetch->response);
    for (uint32_t i = 0; i < entry->headers.count; ++i)
        prFetchHeaderListAdd(fetch->response, entry->headers.data[i].name, entry->headers.data[i].value);
    if (!admits(fetch))
        return;
    if (fetch->redirect != PrFetchRedirect_Manual && followRedirect(fetch))
        return;
    fetch->type = typeOf(fetch);
    fetch->state = FetchState_Body;
    fetch->content.append(entry->body.data, uint32_t(entry->body.size));
    fetch->timing.encodedBodySize = entry->body.size;
    fetch->timing.decodedBodySize = entry->body.size;
    deliver(fetch, PrFetchEvent_Response);
    if (entry->body.size != 0)
        deliver(fetch, PrFetchEvent_Readable);
    if (!fetch->dead && fetch->state == FetchState_Body) {
        fetch->state = FetchState_Done;
        deliver(fetch, PrFetchEvent_End);
    }
}

// Looks the request up in the cache (fetch/#http-network-or-cache-fetch). Answers it and returns true for a fresh
// entry. Keeps a stale entry that has a validator, and adds the conditional headers that revalidate it to the request.
bool lookUp(BuiltinFetch* fetch) {
    BuiltinFetcher* fetcher = fetcherOf(fetch);
    const PrFetchHeader* sent = prFetchHeaderListItems(fetch->sent);
    uint32_t sentCount = prFetchHeaderListCount(fetch->sent);
    FetchCacheControl asked = fetchCacheControlFromHeaders(sent, sentCount);
    if (fetcher->cache == nullptr || prRawStringView(&fetch->method) != "GET" || asked.noStore)
        return false;
    PrStorageRecord record{};
    if (prStorageRead(fetcher->cache, prRawStringView(&fetch->url), &record) != PrStatus_Ok)
        return false;
    FetchCachedResponse entry{};
    bool answered = false;
    if (fetchCacheRead(record.bytes, &entry) && fetchCacheVaryMatches(&entry, sent, sentCount)) {
        FetchCacheControl control = fetchCacheControlFromHeaders(entry.headers.data, entry.headers.count);
        double age = fetchCacheAge(&entry, prClockSystemNow(fetcher->clock));
        // A request's max-age limits the age of the response that it accepts (rfc 9111 section 5.2.1.1).
        bool tooOld = asked.hasMaxAge && age >= asked.maxAge * 1000;
        if (!asked.noCache && !control.noCache && !tooOld && age < fetchCacheLifetime(&entry)) {
            fetch->timing.cacheState = PrFetchCacheState_Local;
            answerFromCache(fetch, &entry);
            answered = true;
        } else {
            PrStringView etag = fetchCacheHeader(entry.headers.data, entry.headers.count, "etag");
            PrStringView modified = fetchCacheHeader(entry.headers.data, entry.headers.count, "last-modified");
            if (etag.data != nullptr)
                prFetchHeaderListAdd(fetch->sent, "If-None-Match", etag);
            if (modified.data != nullptr)
                prFetchHeaderListAdd(fetch->sent, "If-Modified-Since", modified);
            if (etag.data != nullptr || modified.data != nullptr) {
                fetch->revalidated = record;
                record = PrStorageRecord{};
            }
        }
    }
    fetchCachedResponseReset(&entry);
    if (record.handle != nullptr)
        prStorageRecordRelease(fetcher->cache, &record);
    return answered;
}

// A content coding (rfc 9110 8.4.1), and the format of its stream.
struct FetchCoding {
    PrStringView name;
    PrCompressFormat format;
};

// The content codings that a fetch decodes, in the order that a request names them.
constexpr FetchCoding kCodings[] = {
    {"gzip", PrCompressFormat_Gzip},
    {"deflate", PrCompressFormat_Zlib},
    {"br", PrCompressFormat_Brotli},
    {"zstd", PrCompressFormat_Zstd},
};

// Sends the fetch's request for `current`, its current URL, or answers it from the cache.
void request(BuiltinFetch* fetch, const PrUrl* current) {
    BuiltinFetcher* fetcher = fetcherOf(fetch);
    prFetchHeaderListClear(fetch->sent);
    for (uint32_t i = 0; i < prFetchHeaderListCount(fetch->requestHeaders); ++i)
        prFetchHeaderListAdd(fetch->sent, prFetchHeaderListItems(fetch->requestHeaders)[i].name,
            prFetchHeaderListItems(fetch->requestHeaders)[i].value);
    if (!prRawStringIsNull(&fetch->referrer))
        prFetchHeaderListAdd(fetch->sent, "Referer", prRawStringView(&fetch->referrer));
    appendOriginHeader(fetch, current);
    if (fetch->authenticating)
        prFetchHeaderListAdd(fetch->sent, "Authorization", prRawStringView(&fetch->authorization));
    if (prFetchHeaderListFind(fetch->sent, "user-agent").data == nullptr && prRawStringView(&fetcher->userAgent).size != 0)
        prFetchHeaderListAdd(fetch->sent, "User-Agent", prRawStringView(&fetcher->userAgent));
    if (prFetchHeaderListFind(fetch->sent, "accept").data == nullptr)
        prFetchHeaderListAdd(fetch->sent, "Accept", acceptOf(fetch->destination));
    if (prFetchHeaderListFind(fetch->sent, "accept-encoding").data == nullptr && fetcher->compress != nullptr) {
        // The codings that the set decodes, of those that chooseDecoder knows.
        PrTextBuffer codings{};
        for (const FetchCoding& coding : kCodings) {
            if (!prCompressCodecSetDecodes(fetcher->compress, coding.format))
                continue;
            prTextBufferAppendSeparated(&codings, ", ", coding.name);
        }
        if (codings.size != 0)
            prFetchHeaderListAdd(fetch->sent, "Accept-Encoding", prTextBufferView(&codings));
        prTextBufferReset(&codings);
    }
    fetch->timing.requestStart = nowOf(fetch);
    if (lookUp(fetch))
        return;
    RawArray<PrHttpHeader> headers{};
    headersView(fetch->sent, &headers);
    PrStringView body = prRawStringView(&fetch->body);
    PrHttpRequestDesc desc{
        .method = prRawStringView(&fetch->method),
        .url = prRawStringView(&fetch->url),
        .headers = headers.data,
        .headerCount = headers.count,
        .body = prStringBytes(body),
        .event = exchangeEvent,
        .context = fetch,
    };
    fetch->state = FetchState_Waiting;
    fetch->requested = prClockSystemNow(fetcher->clock);
    PrStatus status = prHttpExchangeCreate(fetcher->http, &desc, &fetch->exchange);
    headers.reset();
    if (status != PrStatus_Ok)
        fail(fetch, PrNetError_Protocol);
}

// Chooses the decoder of the response's content coding. An unknown coding is passed on as it was sent.
void chooseDecoder(BuiltinFetch* fetch) {
    BuiltinFetcher* fetcher = fetcherOf(fetch);
    PrStringView coding = prStringTrim(prFetchHeaderListFind(fetch->response, "content-encoding"));
    if (fetcher->compress == nullptr || coding.size == 0)
        return;
    PrCompressFormat format = PrCompressFormat_Gzip;
    if (prAsciiEqualsFold(coding, "gzip") || prAsciiEqualsFold(coding, "x-gzip"))
        format = PrCompressFormat_Gzip;
    else if (prAsciiEqualsFold(coding, "deflate"))
        format = PrCompressFormat_Zlib;
    else if (prAsciiEqualsFold(coding, "br"))
        format = PrCompressFormat_Brotli;
    else if (prAsciiEqualsFold(coding, "zstd"))
        format = PrCompressFormat_Zstd;
    else
        return;
    prCompressDecoderCreate(fetcher->compress, format, &fetch->decoder);
    // A zstd content coding's window is at most 8 MB (rfc 9659 3), which bounds what a response can make the decoder
    // keep.
    if (fetch->decoder != nullptr && format == PrCompressFormat_Zstd)
        prCompressDecoderSetWindowLimit(fetch->decoder, size_t(8) << 20);
}

// Answers a revalidation that the server answered with 304. The cached entry takes the 304's headers in place of its
// own (rfc 9111 section 4.3.4), is stored again, and answers the request with its body.
void answerRevalidated(BuiltinFetch* fetch, PrHttpExchange* exchange) {
    BuiltinFetcher* fetcher = fetcherOf(fetch);
    FetchCachedResponse entry{};
    if (!fetchCacheRead(fetch->revalidated.bytes, &entry)) {
        fetchCachedResponseReset(&entry);
        dropRevalidated(fetch);
        fail(fetch, PrNetError_Protocol);
        return;
    }
    PrFetchHeaderList* merged = prFetchHeaderListCreate();
    uint32_t updates = prHttpExchangeHeaderCount(exchange);
    for (uint32_t i = 0; i < entry.headers.count; ++i) {
        bool replaced = false;
        for (uint32_t k = 0; k < updates && !replaced; ++k)
            replaced = prAsciiEqualsFold(prHttpExchangeHeader(exchange, k).name, entry.headers.data[i].name);
        if (!replaced)
            prFetchHeaderListAdd(merged, entry.headers.data[i].name, entry.headers.data[i].value);
    }
    for (uint32_t k = 0; k < updates; ++k) {
        PrHttpHeader header = prHttpExchangeHeader(exchange, k);
        if (!prAsciiEqualsFold(header.name, "content-length") && !prAsciiEqualsFold(header.name, "content-encoding"))
            prFetchHeaderListAdd(merged, header.name, header.value);
    }
    entry.headers.clear();
    headersView(merged, &entry.headers);
    entry.requested = fetch->requested;
    entry.received = prClockSystemNow(fetcherOf(fetch)->clock);
    PrTextBuffer record{};
    fetchCacheWrite(&entry, &record);
    dropExchange(fetch);
    fetch->timing.cacheState = PrFetchCacheState_Validated;
    answerFromCache(fetch, &entry);
    PrStringView bytes = prTextBufferView(&record);
    prStorageWrite(fetcher->cache, prRawStringView(&fetch->url), prStringBytes(bytes), kPrStorageNeverExpires);
    prTextBufferReset(&record);
    fetchCachedResponseReset(&entry);
    prFetchHeaderListDestroy(merged);
    dropRevalidated(fetch);
}

// Returns true if a 401 is to be fetched again with the URL's credentials (fetch/#http-network-or-cache-fetch,
// isAuthenticationFetch): once, for a request that includes credentials, whose response tainting is not CORS, and that
// sets no Authorization of its own.
bool authenticates(const BuiltinFetch* fetch) {
    if (fetch->status != 401 || fetch->authenticating || prRawStringIsNull(&fetch->authorization) ||
            fetch->tainting == PrFetchResponseType_Cors ||
            prFetchHeaderListFind(fetch->requestHeaders, "authorization").data != nullptr)
        return false;
    if (fetch->credentials == PrFetchCredentials_Include)
        return true;
    if (fetch->credentials != PrFetchCredentials_SameOrigin)
        return false;
    PrUrl* current = nullptr;
    if (prUrlCreate(prRawStringView(&fetch->url), nullptr, PrCharset_Utf8, &current) != PrStatus_Ok)
        return false;
    bool same = isSameOriginAs(fetch, current);
    prUrlDestroy(current);
    return same;
}

// Receives the response that the exchange's head carried.
void receiveResponse(BuiltinFetch* fetch, PrHttpExchange* exchange) {
    BuiltinFetcher* fetcher = fetcherOf(fetch);
    fetch->timing.responseStart = nowOf(fetch);
    fetch->timing.nextHopProtocol = prHttpExchangeProtocol(exchange);
    fetch->status = prHttpExchangeStatus(exchange);
    if (fetch->status == 304 && fetch->revalidated.handle != nullptr) {
        answerRevalidated(fetch, exchange);
        return;
    }
    dropRevalidated(fetch);
    prFetchHeaderListClear(fetch->response);
    for (uint32_t i = 0; i < prHttpExchangeHeaderCount(exchange); ++i) {
        PrHttpHeader header = prHttpExchangeHeader(exchange, i);
        prFetchHeaderListAdd(fetch->response, header.name, header.value);
    }
    if (!admits(fetch))
        return;
    if (authenticates(fetch)) {
        fetch->authenticating = true;
        dropExchange(fetch);
        prFetchHeaderListClear(fetch->response);
        fetch->status = 0;
        fetchCurrent(fetch);
        return;
    }
    if (fetcher->cache != nullptr && !isSafe(fetch) && fetch->status >= 200 && fetch->status < 400) {
        // A request that may change the resource invalidates what the cache has of it (rfc 9111 section 4.4).
        prStorageRemove(fetcher->cache, prRawStringView(&fetch->url));
        PrStringView location = prFetchHeaderListFind(fetch->response, "location");
        PrUrl* base = nullptr;
        PrUrl* target = nullptr;
        prUrlCreate(prRawStringView(&fetch->url), nullptr, PrCharset_Utf8, &base);
        if (location.data != nullptr && prUrlCreate(location, base, PrCharset_Utf8, &target) == PrStatus_Ok) {
            PrRawString origin = prUrlOrigin(target);
            PrRawString own = prUrlOrigin(base);
            if (prRawStringView(&origin) == prRawStringView(&own)) {
                PrRawString key = prUrlSerialize(target, PrUrlSerialization_ExcludeFragment);
                prStorageRemove(fetcher->cache, prRawStringView(&key));
                prRawStringReset(&key);
            }
            prRawStringReset(&origin);
            prRawStringReset(&own);
        }
        prUrlDestroy(target);
        prUrlDestroy(base);
    }
    const PrFetchHeader* received = prFetchHeaderListItems(fetch->response);
    uint32_t receivedCount = prFetchHeaderListCount(fetch->response);
    bool storable = fetcher->cache != nullptr && prRawStringView(&fetch->method) == "GET" &&
        fetchCacheIsStorable(fetch->status, received, receivedCount) &&
        !fetchCacheControlFromHeaders(received, receivedCount).noStore;
    if (prFetchIsRedirectStatus(fetch->status) && fetch->redirect != PrFetchRedirect_Manual) {
        // A redirect's body is not read, so the cache stores it without one.
        if (storable && fetch->redirect == PrFetchRedirect_Follow)
            store(fetch, PrByteView{nullptr, 0});
        if (followRedirect(fetch))
            return;
    }
    fetch->type = typeOf(fetch);
    fetch->state = FetchState_Body;
    fetch->storing = storable;
    chooseDecoder(fetch);
    deliver(fetch, PrFetchEvent_Response);
}

// Sends the CORS preflight of the request (fetch/#cors-preflight-fetch), whose response decides whether the request is
// sent.
void preflight(BuiltinFetch* fetch) {
    BuiltinFetcher* fetcher = fetcherOf(fetch);
    RawArray<PrRawString> names{};
    unsafeHeaderNames(fetch->requestHeaders, &names);
    PrTextBuffer joined{};
    for (uint32_t i = 0; i < names.count; ++i) {
        if (i != 0)
            prTextBufferAppend(&joined, ",");
        prTextBufferAppend(&joined, prRawStringView(&names.data[i]));
        prRawStringReset(&names.data[i]);
    }
    names.reset();
    prFetchHeaderListClear(fetch->sent);
    prFetchHeaderListAdd(fetch->sent, "Accept", "*/*");
    prFetchHeaderListAdd(fetch->sent, "Access-Control-Request-Method", prRawStringView(&fetch->method));
    if (prTextBufferView(&joined).size != 0)
        prFetchHeaderListAdd(fetch->sent, "Access-Control-Request-Headers", prTextBufferView(&joined));
    prTextBufferReset(&joined);
    prFetchHeaderListAdd(fetch->sent, "Origin", serializedOrigin(fetch));
    if (!prRawStringIsNull(&fetch->referrer))
        prFetchHeaderListAdd(fetch->sent, "Referer", prRawStringView(&fetch->referrer));
    if (prRawStringView(&fetcher->userAgent).size != 0)
        prFetchHeaderListAdd(fetch->sent, "User-Agent", prRawStringView(&fetcher->userAgent));
    RawArray<PrHttpHeader> headers{};
    headersView(fetch->sent, &headers);
    PrHttpRequestDesc desc{
        .method = "OPTIONS",
        .url = prRawStringView(&fetch->url),
        .headers = headers.data,
        .headerCount = headers.count,
        .event = exchangeEvent,
        .context = fetch,
    };
    fetch->state = FetchState_Waiting;
    fetch->preflighting = true;
    PrStatus status = prHttpExchangeCreate(fetcher->http, &desc, &fetch->exchange);
    headers.reset();
    if (status != PrStatus_Ok)
        fail(fetch, PrNetError_Protocol);
}

// Returns true if a preflight's Access-Control-Allow-Methods, `list`, allows the request's method: it names the method,
// or it holds `*` and the request has no credentials.
bool allowsMethod(const BuiltinFetch* fetch, const RawArray<PrStringView>& list) {
    bool wildcard = fetch->credentials != PrFetchCredentials_Include;
    for (uint32_t i = 0; i < list.count; ++i) {
        if (list.data[i] == prRawStringView(&fetch->method) || (wildcard && list.data[i] == "*"))
            return true;
    }
    return false;
}

// Returns true if a preflight's Access-Control-Allow-Headers, `list`, allows the header `name`: it names the header, or
// it holds `*`, the request has no credentials, and the header is not Authorization
// (fetch/#cors-non-wildcard-request-header-name).
bool allowsHeader(const BuiltinFetch* fetch, const RawArray<PrStringView>& list, PrStringView name) {
    bool wildcard = fetch->credentials != PrFetchCredentials_Include && !prAsciiEqualsFold(name, "authorization");
    for (uint32_t i = 0; i < list.count; ++i) {
        if (prAsciiEqualsFold(list.data[i], name) || (wildcard && list.data[i] == "*"))
            return true;
    }
    return false;
}

// Receives the response to the CORS preflight, and sends the request if the response allows it.
void receivePreflight(BuiltinFetch* fetch, PrHttpExchange* exchange) {
    PrFetchHeaderList* received = prFetchHeaderListCreate();
    for (uint32_t i = 0; i < prHttpExchangeHeaderCount(exchange); ++i) {
        PrHttpHeader header = prHttpExchangeHeader(exchange, i);
        prFetchHeaderListAdd(received, header.name, header.value);
    }
    uint16_t status = prHttpExchangeStatus(exchange);
    RawArray<PrStringView> methods{};
    RawArray<PrStringView> allowedHeaders{};
    bool allowed = prFetchIsOkStatus(status) &&
        prFetchPassesCors(prFetchHeaderListItems(received), prFetchHeaderListCount(received), fetch->credentials,
            serializedOrigin(fetch)) && headerTokens(received, "access-control-allow-methods", &methods) &&
        headerTokens(received, "access-control-allow-headers", &allowedHeaders);
    if (allowed && !prFetchIsCorsSafelistedMethod(prRawStringView(&fetch->method)))
        allowed = allowsMethod(fetch, methods);
    RawArray<PrRawString> names{};
    unsafeHeaderNames(fetch->requestHeaders, &names);
    for (uint32_t i = 0; i < names.count; ++i) {
        if (allowed)
            allowed = allowsHeader(fetch, allowedHeaders, prRawStringView(&names.data[i]));
        prRawStringReset(&names.data[i]);
    }
    names.reset();
    methods.reset();
    allowedHeaders.reset();
    prFetchHeaderListDestroy(received);
    fetch->preflighting = false;
    dropExchange(fetch);
    if (!allowed) {
        fail(fetch, PrNetError_Blocked);
        return;
    }
    PrUrl* current = nullptr;
    prUrlCreate(prRawStringView(&fetch->url), nullptr, PrCharset_Utf8, &current);
    request(fetch, current);
    prUrlDestroy(current);
}

// Fetches the request's current URL, as main fetch does for the URL that the request starts at and for each that a
// redirect leads to (fetch/#main-fetch). The request's mode and the origins of its URLs decide its response tainting. A
// CORS request that is not simple is preflighted.
void fetchCurrent(BuiltinFetch* fetch) {
    PrUrl* current = nullptr;
    prUrlCreate(prRawStringView(&fetch->url), nullptr, PrCharset_Utf8, &current);
    determineReferrer(fetch, current);
    bool basic = fetch->mode == PrFetchMode_Navigate ||
        (fetch->tainting == PrFetchResponseType_Basic && isSameOriginAs(fetch, current));
    if (basic) {
        request(fetch, current);
    } else if (fetch->mode == PrFetchMode_SameOrigin) {
        fail(fetch, PrNetError_Blocked);
    } else if (fetch->mode == PrFetchMode_NoCors) {
        // An opaque response cannot be a redirect that the client follows or sees.
        if (fetch->redirect != PrFetchRedirect_Follow) {
            fail(fetch, PrNetError_Blocked);
        } else {
            fetch->tainting = PrFetchResponseType_Opaque;
            request(fetch, current);
        }
    } else {
        fetch->tainting = PrFetchResponseType_Cors;
        if (needsPreflight(fetch))
            preflight(fetch);
        else
            request(fetch, current);
    }
    prUrlDestroy(current);
}

void exchangeEvent(void* PR_NULLABLE context, PrHttpExchange* exchange, PrHttpEvent event) {
    BuiltinFetch* fetch = static_cast<BuiltinFetch*>(context);
    ++fetch->holds;
    switch (event) {
        case PrHttpEvent_Response:
            if (fetch->preflighting)
                receivePreflight(fetch, exchange);
            else
                receiveResponse(fetch, exchange);
            break;
        case PrHttpEvent_Readable:
            if (fetch->state == FetchState_Body)
                drain(fetch);
            break;
        case PrHttpEvent_End:
            if (fetch->state == FetchState_Body) {
                fetch->exchangeEnded = true;
                drain(fetch);
            }
            break;
        case PrHttpEvent_Fail:
            fail(fetch, prHttpExchangeError(exchange));
            break;
    }
    release(fetch);
}

// Reads the file that the file: URL `url` names into the fetch's body, writes its MIME type to `*type`, and returns
// true. Returns false if the file cannot be read, or the fetcher has no file system. The path is the URL's
// percent-decoded path, without the slash before a Windows drive letter. The type is the web type
// (PrMimeFormatInfo::webType) of the format that prMimeFormatFromBytes identifies from the file's bytes and name. It is
// the null view if no format is identified, so that sniffing decides.
bool readFile(BuiltinFetch* fetch, PrStringView url, PrStringView* type) {
    PrFileSystem* fs = fetcherOf(fetch)->fs;
    *type = PrStringView{nullptr, 0};
    if (fs == nullptr)
        return false;
    PrUrl* parsed = nullptr;
    if (prUrlCreate(url, nullptr, PrCharset_Utf8, &parsed) != PrStatus_Ok)
        return false;
    PrStringView encoded = prUrlPath(parsed);
    PrTextBuffer path{};
    size_t size = prUrlPercentDecode(encoded, nullptr, 0);
    prTextBufferResize(&path, size);
    prUrlPercentDecode(encoded, path.data, size);
    prUrlDestroy(parsed);
    PrStringView decoded = prTextBufferView(&path);
    if (decoded.size >= 3 && decoded.data[0] == '/' && prAsciiIsLetter(decoded.data[1]) && decoded.data[2] == ':')
        decoded = prStringFrom(decoded, 1);
    const PrBlob* file = prStringFindByte(decoded, '\0') == decoded.size ? prFileOpen(fs, decoded) : nullptr;
    bool read = file != nullptr;
    if (read) {
        PrByteView bytes = prBlobBytes(file);
        fetch->content.append(bytes.data, uint32_t(bytes.size));
        PrMimeFormat format = prMimeFormatFromBytes(bytes, decoded);
        if (format != PrMimeFormat_None)
            *type = prMimeFormatInfo(format).webType;
    }
    prBlobRelease(file);
    prTextBufferReset(&path);
    return read;
}

// Answers a data: URL (fetch/#data-url-processor), a file: URL or about:blank with a response that the fetcher makes.
void answerLocally(BuiltinFetch* fetch) {
    PrStringView url = prRawStringView(&fetch->url);
    fetch->state = FetchState_Body;
    PrRawString type = prRawStringNull();
    if (prAsciiStartsWithFold(url, "file:")) {
        PrStringView fileType{nullptr, 0};
        if (!readFile(fetch, url, &fileType)) {
            fail(fetch, PrNetError_Io);
            return;
        }
        if (fileType.data != nullptr)
            type = prRawStringCopy(fileType);
    } else if (prFetchBlobIsUrl(url)) {
        // fetch/#scheme-fetch: a GET of a blob that the store has, and otherwise a network error.
        const PrFetchBlob* blob = fetch->blob;
        if (blob == nullptr || prRawStringView(&fetch->method) != "GET") {
            fail(fetch, PrNetError_Protocol);
            return;
        }
        PrByteView bytes = prFetchBlobBytes(blob);
        fetch->content.append(bytes.data, uint32_t(bytes.size));
        PrTextBuffer length{};
        prTextBufferAppendU64(&length, bytes.size, 10);
        prFetchHeaderListAdd(fetch->response, "Content-Length", prTextBufferView(&length));
        prTextBufferReset(&length);
        type = prRawStringCopy(prFetchBlobType(blob));
    } else if (prAsciiStartsWithFold(url, "data:")) {
        PrRawString body = prRawStringNull();
        if (prUrlProcessData(url, &body, &type) != PrStatus_Ok) {
            prRawStringReset(&body);
            prRawStringReset(&type);
            fail(fetch, PrNetError_Protocol);
            return;
        }
        PrStringView bytes = prRawStringView(&body);
        fetch->content.append(reinterpret_cast<const uint8_t*>(bytes.data), uint32_t(bytes.size));
        prRawStringReset(&body);
    } else {
        type = prRawStringCopy("text/html;charset=utf-8");
    }
    if (!prRawStringIsNull(&type))
        prFetchHeaderListAdd(fetch->response, "Content-Type", prRawStringView(&type));
    prRawStringReset(&type);
    fetch->status = 200;
    deliver(fetch, PrFetchEvent_Response);
    if (fetch->content.count != 0)
        deliver(fetch, PrFetchEvent_Readable);
    if (!fetch->dead) {
        fetch->state = FetchState_Done;
        deliver(fetch, PrFetchEvent_End);
    }
}

// Starts the fetch, from a task, so that its events come after the call that made it.
void start(void* PR_NULLABLE context) {
    BuiltinFetch* fetch = static_cast<BuiltinFetch*>(context);
    if (!fetch->dead) {
        if (fetch->local)
            answerLocally(fetch);
        else if (fetcherOf(fetch)->http != nullptr && (prAsciiStartsWithFold(prRawStringView(&fetch->url), "http:") ||
                prAsciiStartsWithFold(prRawStringView(&fetch->url), "https:")))
            fetchCurrent(fetch);
        else
            fail(fetch, PrNetError_Protocol);
    }
    release(fetch);
}

// Takes more of the exchange's content, from a task, once the client read enough to make room.
void resume(void* PR_NULLABLE context) {
    BuiltinFetch* fetch = static_cast<BuiltinFetch*>(context);
    fetch->resumePosted = false;
    if (!fetch->dead && fetch->state == FetchState_Body && fetch->exchange != nullptr)
        drain(fetch);
    release(fetch);
}

// Fetcher functions

PrNet* fetcherNet(const PrFetchNetwork* base) {
    return static_cast<const BuiltinFetcher*>(base)->net;
}

PrFetchBlobStore* fetcherBlobStore(const PrFetchNetwork* base) {
    return static_cast<const BuiltinFetcher*>(base)->blobStore;
}

PrStringView fetcherUserAgent(const PrFetchNetwork* base) {
    return prRawStringView(&static_cast<const BuiltinFetcher*>(base)->userAgent);
}

const PrClock* fetcherClock(const PrFetchNetwork* base) {
    return static_cast<const BuiltinFetcher*>(base)->clock;
}

uint32_t fetcherFetchCount(const PrFetchNetwork* base) {
    return static_cast<const BuiltinFetcher*>(base)->fetches.load();
}

void destroyFetcher(PrFetchNetwork* base) {
    BuiltinFetcher* fetcher = static_cast<BuiltinFetcher*>(base);
    PR_ASSERT(fetcher->fetches.load() == 0);
    prRawStringReset(&fetcher->userAgent);
    prFetchBlobStoreDestroy(fetcher->blobStore);
    prMemoryFree(fetcher);
}

void destroyFetch(PrFetch* handle) {
    BuiltinFetch* fetch = static_cast<BuiltinFetch*>(handle);
    PR_ASSERT(!fetch->dead);
    fetch->dead = true;
    fetch->fetcher->fetches.fetchSub(1);
    dropExchange(fetch);
    dropRevalidated(fetch);
    if (fetch->holds == 0)
        freeFetch(fetch);
}

uint16_t fetchStatus(const PrFetch* handle) {
    const BuiltinFetch* fetch = static_cast<const BuiltinFetch*>(handle);
    return fetch->state == FetchState_Failed || fetch->state < FetchState_Body ? 0 : fetch->status;
}

PrStringView fetchUrl(const PrFetch* handle) {
    return prRawStringView(&static_cast<const BuiltinFetch*>(handle)->url);
}

PrFetchResponseType fetchResponseType(const PrFetch* handle) {
    const BuiltinFetch* fetch = static_cast<const BuiltinFetch*>(handle);
    bool received = fetch->state != FetchState_Failed && fetch->state >= FetchState_Body;
    return received ? fetch->type : PrFetchResponseType_Basic;
}

uint32_t fetchHeaderCount(const PrFetch* handle) {
    const BuiltinFetch* fetch = static_cast<const BuiltinFetch*>(handle);
    if (fetch->state == FetchState_Failed || fetch->state < FetchState_Body)
        return 0;
    return prFetchHeaderListCount(fetch->response);
}

PrFetchHeader fetchHeader(const PrFetch* handle, uint32_t index) {
    const BuiltinFetch* fetch = static_cast<const BuiltinFetch*>(handle);
    return PrFetchHeader{
        prFetchHeaderListItems(fetch->response)[index].name,
        prFetchHeaderListItems(fetch->response)[index].value,
    };
}

size_t fetchRead(PrFetch* handle, uint8_t* output, size_t capacity) {
    BuiltinFetch* fetch = static_cast<BuiltinFetch*>(handle);
    uint32_t available = fetch->content.count - fetch->contentStart;
    uint32_t taken = capacity < available ? uint32_t(capacity) : available;
    prMemCopy(output, fetch->content.data + fetch->contentStart, taken);
    fetch->contentStart += taken;
    if (fetch->contentStart == fetch->content.count) {
        fetch->content.clear();
        fetch->contentStart = 0;
    }
    if (fetch->stalled && fetch->state == FetchState_Body && !fetch->resumePosted) {
        fetch->resumePosted = true;
        ++fetch->holds;
        prNetPost(fetch->fetcher->net, resume, fetch);
    }
    return taken;
}

PrNetError fetchError(const PrFetch* handle) {
    return static_cast<const BuiltinFetch*>(handle)->error;
}

PrStringView fetchSentReferrer(const PrFetch* handle) {
    const BuiltinFetch* fetch = static_cast<const BuiltinFetch*>(handle);
    return prRawStringIsNull(&fetch->referrer) ? PrStringView{nullptr, 0} : prRawStringView(&fetch->referrer);
}

PrFetchTiming fetchTiming(const PrFetch* handle) {
    return static_cast<const BuiltinFetch*>(handle)->timing;
}

PrStatus createFetch(PrFetchNetwork* base, const PrFetchRequestDesc* desc, PrFetchFn PR_NULLABLE event,
        void* PR_NULLABLE context, PrFetch* PR_NULLABLE* PR_NONNULL out) {
    PrUrl* url = nullptr;
    if (prUrlCreate(desc->url, nullptr, PrCharset_Utf8, &url) != PrStatus_Ok)
        return PrStatus_InvalidData;
    PrUrl* referrer = nullptr;
    if (desc->referrer.data != nullptr &&
            prUrlCreate(desc->referrer, nullptr, PrCharset_Utf8, &referrer) != PrStatus_Ok) {
        prUrlDestroy(url);
        return PrStatus_InvalidData;
    }
    BuiltinFetch* fetch = allocZeroed<BuiltinFetch>();
    fetch->timing.startTime = prClockNow(fetcherClock(base));
    fetch->timing.postRedirectStart = fetch->timing.startTime;
    fetch->timing.timingAllowPassed = true;
    if (referrer != nullptr)
        fetch->referrer = prUrlSerialize(referrer, PrUrlSerialization_Whole);
    prUrlDestroy(referrer);
    fetch->origin = prRawStringCopy(desc->origin.data != nullptr ? desc->origin : PrStringView{"null"});
    fetch->authorization = prRawStringNull();
    if (desc->authorization.data != nullptr)
        fetch->authorization = prRawStringCopy(desc->authorization);
    fetch->referrerPolicy = desc->referrerPolicy;
    fetch->mode = desc->mode;
    fetch->credentials = desc->credentials;
    fetch->embedderPolicy = desc->embedderPolicy;
    fetch->fetcher = static_cast<BuiltinFetcher*>(base);
    fetch->destroyFn = destroyFetch;
    fetch->statusFn = fetchStatus;
    fetch->urlFn = fetchUrl;
    fetch->responseTypeFn = fetchResponseType;
    fetch->headerCountFn = fetchHeaderCount;
    fetch->headerFn = fetchHeader;
    fetch->readFn = fetchRead;
    fetch->errorFn = fetchError;
    fetch->timingFn = fetchTiming;
    fetch->sentReferrerFn = fetchSentReferrer;
    fetch->event = event;
    fetch->context = context;
    PrStringView scheme = prUrlScheme(url);
    fetch->local = scheme == "data" || scheme == "file" || scheme == "blob" || (scheme == "about" && prUrlPath(url) == "blank");
    fetch->url = prUrlSerialize(url, PrUrlSerialization_ExcludeFragment);
    prUrlDestroy(url);
    if (prFetchBlobIsUrl(prRawStringView(&fetch->url)))
        fetch->blob = prFetchBlobStoreResolve(fetch->fetcher->blobStore, prRawStringView(&fetch->url));
    fetch->method = prRawStringCopy(desc->method.data != nullptr ? desc->method : PrStringView{"GET"});
    fetch->requestHeaders = prFetchHeaderListCreate();
    fetch->sent = prFetchHeaderListCreate();
    fetch->response = prFetchHeaderListCreate();
    prFetchHeaderListAppend(fetch->requestHeaders, desc->headers, desc->headerCount);
    fetch->body = prRawStringCopy(prStringFromBytes(desc->body));
    fetch->destination = desc->destination;
    fetch->redirect = desc->redirect;
    fetch->holds = 1;
    fetch->fetcher->fetches.fetchAdd(1);
    prNetPost(fetch->fetcher->net, start, fetch);
    *out = fetch;
    return PrStatus_Ok;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrFetchNetwork* prFetchBuiltinCreate(const PrFetchNetworkDesc* desc) {
    BuiltinFetcher* fetcher = allocZeroed<BuiltinFetcher>();
    fetcher->destroyFn = destroyFetcher;
    fetcher->fetchCreateFn = createFetch;
    fetcher->netFn = fetcherNet;
    fetcher->blobStoreFn = fetcherBlobStore;
    fetcher->userAgentFn = fetcherUserAgent;
    fetcher->clockFn = fetcherClock;
    fetcher->fetchCountFn = fetcherFetchCount;
    fetcher->net = desc->net;
    fetcher->clock = desc->clock != nullptr ? desc->clock : prNetClock(desc->net);
    fetcher->blobStore = prFetchBlobStoreCreate();
    fetcher->http = desc->http;
    fetcher->fs = desc->fs;
    fetcher->compress = desc->compress;
    fetcher->cache = desc->cache;
    PrStringView userAgent = desc->userAgent.data == nullptr ? kPrFetchDefaultUserAgent : desc->userAgent;
    fetcher->userAgent = prRawStringCopy(userAgent);
    return fetcher;
}
