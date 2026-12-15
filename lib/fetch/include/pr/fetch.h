// Fetches: resources requested by URL, as the web's documents and APIs request them (fetch/#fetching).
//
// A fetch follows the contract of its fetcher's network (pr/net.h): its callbacks run on the network's loop, and it is
// used there. A fetcher is an interface, so that a host can bring the fetching of a platform that has its own, as a
// browser does.
//
// fetch - https://fetch.spec.whatwg.org/

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/clock.h"
#include "pr/compress.h"
#include "pr/file.h"
#include "pr/http.h"
#include "pr/mime.h"
#include "pr/net.h"
#include "pr/status.h"
#include "pr/storage.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A network that performs fetches, created by prFetchNetworkCreate (pr/fetch_select.h) or by a backend's constructor.
typedef struct PrFetchNetwork PrFetchNetwork;

// The blob URLs that a source answers.
typedef struct PrFetchBlobStore PrFetchBlobStore;

// One fetch: a request, and the response that it receives.
typedef struct PrFetch PrFetch;

// A header (fetch/#concept-header): its name, matched without regard to ASCII case, and its value.
typedef struct PrFetchHeader {
    PrStringView name;
    PrStringView value;
} PrFetchHeader;

// What a fetched resource is for (fetch/#concept-request-destination).
enum {
    PrFetchDestination_Empty,       // a script's fetch() or XMLHttpRequest
    PrFetchDestination_Document,    // a document: a top-level navigable's, or one that a link preloads
    PrFetchDestination_Frame,       // the document of a frame element
    PrFetchDestination_Iframe,      // the document of an iframe element
    PrFetchDestination_Script,
    PrFetchDestination_Style,
    PrFetchDestination_Image,
    PrFetchDestination_Font,
    PrFetchDestination_Media,   // audio or video
    PrFetchDestination_Object,  // the resource of an object element, or a document that its navigable navigates to
    PrFetchDestination_Embed,   // the resource of an embed element, or a document that its navigable navigates to
    PrFetchDestination_Json,    // a JSON module script
};
typedef uint8_t PrFetchDestination;

// What a fetch does with a redirect (fetch/#concept-request-redirect-mode).
enum {
    PrFetchRedirect_Follow,     // fetches what the redirect names
    PrFetchRedirect_Error,      // fails
    PrFetchRedirect_Manual,     // receives the redirect as the response
};
typedef uint8_t PrFetchRedirect;

// How a request treats another origin (fetch/#concept-request-mode).
enum {
    PrFetchMode_NoCors,         // a response from another origin is opaque
    PrFetchMode_Cors,           // a response from another origin passes the CORS check, or the fetch fails
    PrFetchMode_SameOrigin,     // a request to another origin fails
    PrFetchMode_Navigate,       // a navigation's document, which may come from any origin
};
typedef uint8_t PrFetchMode;

// How a request uses the HTTP cache (fetch/#concept-request-cache-mode).
enum {
    PrFetchCache_Default,
    PrFetchCache_NoStore,
    PrFetchCache_Reload,
    PrFetchCache_NoCache,
    PrFetchCache_ForceCache,
    PrFetchCache_OnlyIfCached,
};
typedef uint8_t PrFetchCache;

// To which origins a request sends credentials, and from which it accepts them
// (fetch/#concept-request-credentials-mode).
enum {
    PrFetchCredentials_SameOrigin,  // to and from the request's own origin
    PrFetchCredentials_Omit,        // to and from none
    PrFetchCredentials_Include,     // to and from every origin; a CORS response must allow them
};
typedef uint8_t PrFetchCredentials;

// How much of its referrer a request sends (referrer-policy/#referrer-policies).
enum {
    PrFetchReferrerPolicy_Default,  // the empty policy, which acts as StrictOriginWhenCrossOrigin
    PrFetchReferrerPolicy_NoReferrer,
    PrFetchReferrerPolicy_NoReferrerWhenDowngrade,
    PrFetchReferrerPolicy_SameOrigin,
    PrFetchReferrerPolicy_Origin,
    PrFetchReferrerPolicy_StrictOrigin,
    PrFetchReferrerPolicy_OriginWhenCrossOrigin,
    PrFetchReferrerPolicy_StrictOriginWhenCrossOrigin,
    PrFetchReferrerPolicy_UnsafeUrl,
};
typedef uint8_t PrFetchReferrerPolicy;

// What a response reveals of itself (fetch/#concept-response-type). The fetch reads the whole response whatever its
// type. A client that hands the response to a script filters it as its type says (fetch/#concept-filtered-response).
enum {
    PrFetchResponseType_Basic,          // from the request's own origin, or a navigation's
    PrFetchResponseType_Cors,           // from another origin, which passed the CORS check
    PrFetchResponseType_Opaque,         // from another origin, for a no-cors request
    PrFetchResponseType_OpaqueRedirect, // a redirect that a request whose redirect mode is Manual received
};
typedef uint8_t PrFetchResponseType;

// How the HTTP cache took part in a response (resource-timing/#performanceresourcetiming-cache-mode).
enum {
    PrFetchCacheState_None,         // the network answered
    PrFetchCacheState_Local,        // the cache answered without asking the network
    PrFetchCacheState_Validated,    // the cache answered once the network confirmed its entry
};
typedef uint8_t PrFetchCacheState;

// A fetch's measurements (fetch/#fetch-timing-info, fetch/#response-body-info). Each moment is on the clock of the
// fetcher that made the fetch (prFetchNetworkClock), and is absent if it has not happened or the fetcher does not
// measure it. The moments of a connection are not measured.
typedef struct PrFetchTiming {
    PrClockTime startTime;
    PrClockTime redirectStart;
    PrClockTime redirectEnd;
    PrClockTime postRedirectStart;
    PrClockTime requestStart;
    PrClockTime responseStart;
    PrClockTime endTime;

    // The ALPN ID of the connection, valid for the life of the program, or the null view for none.
    PrStringView nextHopProtocol;

    uint64_t encodedBodySize;       // the bytes of the body as they arrived, before its content codings are decoded
    uint64_t decodedBodySize;
    uint32_t redirectCount;
    PrFetchCacheState cacheState;
    bool timingAllowPassed;         // true if every response passed the TAO check (fetch/#concept-tao-check)
    bool crossOriginRedirect;       // true if a redirect led from one origin to another
} PrFetchTiming;

// What happened to a fetch. Redirect is delivered once for each redirect that the fetch follows, and Readable each time
// bytes arrive while none were waiting. Every other event is delivered at most once.
enum {
    // A redirect response that the fetch is about to follow (fetch/#http-redirect-fetch). During the event, prFetchUrl,
    // prFetchStatus and the headers describe the redirect response. A fetcher whose host follows redirects itself does
    // not deliver this event.
    PrFetchEvent_Redirect,

    PrFetchEvent_Response,      // the response's status and headers arrived
    PrFetchEvent_Readable,      // bytes of the body arrived while none were waiting to be read
    PrFetchEvent_End,           // the body is complete; the bytes that arrived before can still be read
    PrFetchEvent_Fail,          // a network error (fetch/#concept-network-error), whose reason prFetchError gives
};
typedef uint8_t PrFetchEvent;

// Called on the network's loop with each event of `fetch`.
typedef void (*PrFetchFn)(void* PR_NULLABLE context, PrFetch* fetch, PrFetchEvent event);

// What caused a request (fetch/#request-initiator-type), which Resource Timing reports.
enum {
    PrFetchInitiator_Other,
    PrFetchInitiator_Audio,
    PrFetchInitiator_Beacon,
    PrFetchInitiator_Css,
    PrFetchInitiator_Embed,
    PrFetchInitiator_Fetch,
    PrFetchInitiator_Frame,
    PrFetchInitiator_Iframe,
    PrFetchInitiator_Image,
    PrFetchInitiator_Img,
    PrFetchInitiator_Input,
    PrFetchInitiator_Link,
    PrFetchInitiator_Navigation,
    PrFetchInitiator_Object,
    PrFetchInitiator_Script,
    PrFetchInitiator_Track,
    PrFetchInitiator_Video,
    PrFetchInitiator_XmlHttpRequest,
};
typedef uint8_t PrFetchInitiator;

// Returns the name of `initiator` as initiatorType spells it.
PrStringView prFetchInitiatorName(PrFetchInitiator initiator);

// An embedder policy value (html/#embedder-policy-value). It states what a document or worker requires of the resources
// that it loads from other origins without CORS.
enum {
    PrFetchEmbedderPolicy_UnsafeNone,       // no requirement
    PrFetchEmbedderPolicy_RequireCorp,      // every such response has a Cross-Origin-Resource-Policy that allows it
    PrFetchEmbedderPolicy_Credentialless,   // as RequireCorp, but only for responses to requests with credentials;
                                            // no-cors requests to other origins send none
};
typedef uint8_t PrFetchEmbedderPolicy;

// Returns true if `policy` is compatible with cross-origin isolation (html/#compatible-with-cross-origin-isolation).
bool prFetchEmbedderPolicyIsolates(PrFetchEmbedderPolicy policy);

// The facts of a response that the cross-origin resource policy check reads beyond its header.
enum {
    // The response's request includes credentials (fetch/#response-request-includes-credentials).
    PrFetchCorpCheckFlag_IncludesCredentials = 1u << 0,

    // The response is to a nested navigation, which only an embedder policy restricts.
    PrFetchCorpCheckFlag_ForNavigation = 1u << 1,
};
typedef uint8_t PrFetchCorpCheckFlags;

// A response that the cross-origin resource policy check (fetch/#cross-origin-resource-policy-check) decides on, and
// the document or worker that would use it.
typedef struct PrFetchCorpCheckDesc {
    PrStringView origin;                    // the serialized origin of the document or worker
    PrFetchEmbedderPolicy embedderPolicy;   // the embedder policy of the document or worker
    PrStringView url;                       // the response's URL

    // The value of the response's Cross-Origin-Resource-Policy headers, or the null view if it has none.
    PrStringView policy;

    PrFetchCorpCheckFlags flags;
} PrFetchCorpCheckDesc;

// Returns true if the cross-origin resource policy check allows the response to be used.
bool prFetchCrossOriginResourcePolicyAllows(const PrFetchCorpCheckDesc* desc);

// Returns true if a response with the `count` headers in `headers` passes the CORS check (fetch/#cors-check) for a
// request with credentials mode `credentials` and serialized origin `origin` (fetch/#serializing-a-request-origin). If
// the response repeats a CORS header, the combined value matches nothing, so the check fails.
bool prFetchPassesCors(const PrFetchHeader* PR_NULLABLE headers, uint32_t count, PrFetchCredentials credentials,
    PrStringView origin);

// Returns true if the response's request includes credentials (fetch/#response-request-includes-credentials). This
// requires a credentials mode that includes credentials for the URL's origin, and an embedder policy that allows them
// (fetch/#cross-origin-embedder-policy-allows-credentials). The credentialless policy disallows them for a cross-origin
// no-cors request.
bool prFetchIncludesCredentials(PrFetchCredentials credentials, PrFetchMode mode, PrFetchEmbedderPolicy embedderPolicy,
    PrFetchResponseType tainting);

// The facts about a response that main fetch checks before a fetcher delivers it (fetch/#main-fetch).
typedef struct PrFetchResponseCheck {
    PrStringView url;                       // the response's URL
    const PrFetchHeader* PR_NULLABLE headers;
    uint32_t headerCount;

    // `origin` is the request's serialized origin, "null" for an opaque origin, which the cross-origin resource policy
    // check reads. `corsOrigin` is the origin that the CORS check compares, which is also "null" if the request's
    // origin is tainted (fetch/#serializing-a-request-origin).
    PrStringView origin;
    PrStringView corsOrigin;

    PrFetchDestination destination;
    PrFetchCredentials credentials;
    PrFetchEmbedderPolicy embedderPolicy;   // the embedder policy of the request's client
    PrFetchResponseType tainting;           // the response tainting (fetch/#concept-request-response-tainting)
    bool includesCredentials;               // as computed by prFetchIncludesCredentials
    bool redirectFollowed;                  // a redirect that the fetch will follow, not the final response
} PrFetchResponseCheck;

// Returns true if a fetcher may deliver the response. A response to a CORS request must pass the CORS check
// (prFetchPassesCors). An opaque response must pass the cross-origin resource policy check
// (prFetchCrossOriginResourcePolicyAllows). The final response must have a MIME type that its destination accepts
// (prFetchIsBlockedByMimeType). If the response is refused, the fetch fails with a network error.
bool prFetchAdmitsResponse(const PrFetchResponseCheck* check);

// A request (fetch/#concept-request).
typedef struct PrFetchRequestDesc {
    PrStringView url;           // an absolute URL
    PrStringView method;        // a method, such as "POST", or the null view for GET

    // The request's headers. The fetcher adds the headers that the request leaves out, such as User-Agent and Accept.
    const PrFetchHeader* PR_NULLABLE headers;
    uint32_t headerCount;

    PrByteView body;
    PrFetchDestination destination;
    PrFetchMode mode;
    PrFetchCredentials credentials;
    PrFetchRedirect redirect;

    // The serialized origin of the request (fetch/#concept-request-origin), such as "https://example.com", or "null"
    // for an opaque origin. The null view stands for a request without a client, such as a navigation that the user
    // starts, and is an opaque origin too.
    PrStringView origin;

    // The URL of the document or worker that makes the request (fetch/#concept-request-referrer), or the null view for
    // no referrer. The policy decides how much of it the request sends.
    PrStringView referrer;
    PrFetchReferrerPolicy referrerPolicy;

    // The embedder policy of the request's client (fetch/#concept-request-client). If the cross-origin resource policy
    // check refuses the response to a no-cors request to another origin, the fetch fails with a network error. If the
    // policy is Credentialless, a no-cors request to another origin sends no credentials
    // (fetch/#cross-origin-embedder-policy-allows-credentials).
    PrFetchEmbedderPolicy embedderPolicy;

    // The Authorization that the URL's credentials give the request (fetch/#concept-request-use-url-credentials-flag),
    // or the null view. A network fetch sends it, apart from the request's headers so that no preflight asks for it,
    // once a 401 asks for it of a request that includes credentials, sets no Authorization of its own, and whose
    // response tainting is not CORS (fetch/#http-network-or-cache-fetch).
    PrStringView authorization;
} PrFetchRequestDesc;

// The engine's default User-Agent value (fetch/#default-user-agent-value), which a fetcher sends if its host gives
// none.
PR_CONSTANT char kPrFetchDefaultUserAgent[] = "Mozilla/5.0 (compatible; Prax)";

// What a fetcher fetches with.
typedef struct PrFetchNetworkDesc {
    PrNet* net;                 // the network whose loop runs the fetches

    // The clock that the fetches' moments are measured on, and that the cache's dates are read from. A host gives its
    // pages' clock, whose times the pages relate the moments to. It must outlive the source. If null, it is the
    // network's (prNetClock).
    const PrClock* PR_NULLABLE clock;

    // The source of HTTP exchanges, on the same network. Without it, an http: or https: URL is a network error.
    PrHttp* PR_NULLABLE http;

    // The file system that file: URLs name files of, which must outlive the source. Without it, a file: URL is a
    // network error.
    PrFileSystem* PR_NULLABLE fs;

    // The codec that decodes content codings. Without it, a request asks for none, and a body arrives as it was sent.
    const PrCompressCodecSet* PR_NULLABLE compress;

    // The store of the HTTP cache (rfc 9111), which the fetcher reads and writes as a private cache does. Without it,
    // nothing is cached.
    PrStorage* PR_NULLABLE cache;

    // The User-Agent of each request that has none of its own, which the view is copied from. The null view stands for
    // kPrFetchDefaultUserAgent, and the empty view sends none.
    PrStringView userAgent;
} PrFetchNetworkDesc;

// Frees the source. Its fetches must be destroyed first. Called on the network's loop, outside the callbacks of its
// fetches.
void prFetchNetworkDestroy(PrFetchNetwork* PR_NULLABLE fetcher);

// Returns the source's default User-Agent value (fetch/#default-user-agent-value): what a request that has no
// User-Agent of its own sends, and what navigator.userAgent gives a page that the source fetches for. The source holds
// it unchanged for its life, so any thread may read it. The view is valid while the source lives.
PrStringView prFetchNetworkUserAgent(const PrFetchNetwork* fetcher);

// Returns the network whose loop runs the source's fetches.
PrNet* prFetchNetworkNet(const PrFetchNetwork* fetcher);

// Returns the source's clock (PrFetchNetworkDesc::clock), which its fetches' moments are measured on.
const PrClock* prFetchNetworkClock(const PrFetchNetwork* fetcher);

// Returns how many fetches of the source exist: made by prFetchCreate and not yet destroyed. A fetch's owner destroys
// it once it ends, so a host that waits for its network waits until none exists, whatever the documents that started
// the fetches became, as a keepalive request outlives its document. A source that passes requests on to another counts
// those it passed as fetches of its own. Any thread may call it, and a thread other than the loop's reads the count as
// it stood at some moment of the call.
uint32_t prFetchNetworkFetchCount(const PrFetchNetwork* fetcher);

// Starts fetching what `desc` requests, and writes the fetch to `*out`. The fetch delivers its events to `event`:
// Redirect for each redirect that it follows, then Response and the body, or Fail. Its first event comes after this
// call. Returns InvalidData for a URL or a referrer that does not parse. On failure, `*out` is null.
PrStatus prFetchCreate(PrFetchNetwork* fetcher, const PrFetchRequestDesc* desc, PrFetchFn PR_NULLABLE event,
    void* PR_NULLABLE context, PrFetch* PR_NULLABLE* PR_NONNULL out);

// Abandons the fetch if it has not ended, and frees it. Its callback is not called again. A fetch may be destroyed
// during its own callback.
void prFetchDestroy(PrFetch* PR_NULLABLE fetch);

// Returns the response's status (fetch/#concept-response-status): the redirect's during Redirect, and zero before the
// first response and for a network error.
uint16_t prFetchStatus(const PrFetch* fetch);

// Returns the URL of the response, after the redirects that the fetch followed, without its fragment. The view is valid
// while the fetch lives.
PrStringView prFetchUrl(const PrFetch* fetch);

// Returns the response's type, which is Basic before Response and for a network error.
PrFetchResponseType prFetchResponseType(const PrFetch* fetch);

// Return the response's headers, or none before Response. Each view stays valid while the fetch lives.
uint32_t prFetchHeaderCount(const PrFetch* fetch);
PrFetchHeader prFetchHeader(const PrFetch* fetch, uint32_t index);

// Returns the values of the response's headers named `name`, combined as getting a header combines them
// (fetch/#concept-header-list-get), or the null string if it has none. The caller releases the string with
// prRawStringReset.
PrRawString prFetchHeaderCombined(const PrFetch* fetch, PrStringView name);

// Extracts the MIME type of the response from its Content-Type headers (prFetchExtractMimeType), and writes it to
// `*out`. Returns false, and writes null, if the headers give no type.
bool prFetchResponseMimeType(const PrFetch* fetch, PrMimeType* PR_NULLABLE* PR_NONNULL out);

// Copies up to `capacity` bytes of the body that arrived into `output`, and returns how many it copied. The body is
// decoded from its content codings. Returns zero once every byte that arrived has been read. Readable is delivered
// again only when more bytes arrive after that.
size_t prFetchRead(PrFetch* fetch, uint8_t* PR_NULLABLE output, size_t capacity);

// Returns why the fetch failed, or None if it has not.
PrNetError prFetchError(const PrFetch* fetch);

// Returns the referrer that the fetch's last request sent, as its policy left it (fetch/#concept-request-referrer), or
// the null view for none. The view is valid while the fetch lives.
PrStringView prFetchSentReferrer(const PrFetch* fetch);

// Returns the fetch's measurements so far. All are zero for a fetcher that does not measure.
PrFetchTiming prFetchTiming(const PrFetch* fetch);

// ---------------------------------------------------------------------------------------------------------------------
// Whole responses

// The result of a fetch that reads the whole response: the response, with its body read to its end, or why none
// arrived. The views are valid during the call that receives the result.
typedef struct PrFetchResult {
    // Ok for a response, whatever its status. Any other value means that no response arrived: a network error, or a
    // reason that the receiver gives, such as Lost when the receiver went away first.
    PrStatus status;
    PrFetchResponseType type;
    uint16_t responseStatus;                    // the response's status (fetch/#concept-response-status)
    PrStringView url;                           // after the redirects that the fetch followed, without its fragment
    const PrFetchHeader* PR_NULLABLE headers;
    uint32_t headerCount;
    PrByteView body;                            // decoded from its content codings
} PrFetchResult;

// Called once with a fetch's result.
typedef void (*PrFetchResultFn)(void* PR_NULLABLE context, const PrFetchResult* result);

// Returns true if `status` is an ok status (fetch/#ok-status), from 200 to 299.
bool prFetchIsOkStatus(uint16_t status);

// Returns true if `status` is a redirect status (fetch/#redirect-status): 301, 302, 303, 307 or 308.
bool prFetchIsRedirectStatus(uint16_t status);

// ---------------------------------------------------------------------------------------------------------------------
// Fetches of a client
//
// A request that a script makes through its client (fetch/#concept-request-client), the environment of a document or a
// worker, as fetch() and XMLHttpRequest make one. The client completes the request: it parses the URL against its base
// URL, gives the request its origin and its referrer, and fetches it with its fetcher. The client reads the whole
// response before it passes the response on, filtered as its type says (fetch/#concept-filtered-response): a basic
// response without Set-Cookie, a CORS response with the headers that it exposes, and an opaque response with no status,
// URL, headers or body. Lost says that the client went away before the response arrived.

// A request that a script makes through its client.
typedef struct PrFetchClientRequest {
    PrStringView url;                           // a URL, which parses against the client's base URL
    PrStringView method;                        // a normalized method that is not forbidden, or the null view for GET
    const PrFetchHeader* PR_NULLABLE headers;   // the headers that the script set, which its guard allowed
    uint32_t headerCount;
    PrByteView body;
    PrFetchMode mode;                           // any mode but Navigate
    PrFetchCredentials credentials;
    PrFetchRedirect redirect;
    PrFetchInitiator initiator;

    // The policy, or Default for the client's, and the referrer: a URL, empty for none, or the null view for the
    // client's own.
    PrFetchReferrerPolicy referrerPolicy;
    PrStringView referrer;

    // True if the request outlives its client (fetch/#request-keepalive-flag), as a beacon does: the client going away
    // stops waiting for the response, which is then Lost, without cancelling the request.
    bool keepalive;

    // True if the URL's credentials are the request's (fetch/#concept-request-use-url-credentials-flag), as an
    // XMLHttpRequest's are: the URL goes without them, which become its Authorization where it includes credentials. A
    // URL with credentials is refused otherwise.
    bool useUrlCredentials;
} PrFetchClientRequest;

// ---------------------------------------------------------------------------------------------------------------------
// Methods and headers (fetch/#methods, fetch/#terminology-headers)
//
// Names are matched without regard to ASCII case. A value is the header's value as it would be sent.

// Returns true if `method` is a method (fetch/#concept-method): a token (rfc 9110, section 5.6.2).
bool prFetchIsMethod(PrStringView method);

// Returns true if `method` is CONNECT, TRACE or TRACK (fetch/#forbidden-method).
bool prFetchIsForbiddenMethod(PrStringView method);

// Returns true if `method` is GET, HEAD or POST (fetch/#cors-safelisted-method).
bool prFetchIsCorsSafelistedMethod(PrStringView method);

// Returns `method` with DELETE, GET, HEAD, OPTIONS, POST and PUT in upper case, and any other method as it is
// (fetch/#concept-method-normalize). The view is `method` itself or a literal.
PrStringView prFetchNormalizeMethod(PrStringView method);

// Returns true if `name` is a header name (fetch/#header-name): a token.
bool prFetchIsHeaderName(PrStringView name);

// Returns true if `value` is a header value (fetch/#header-value): no leading or trailing HTTP tab or space, and no
// NUL, CR or LF.
bool prFetchIsHeaderValue(PrStringView value);

// Returns `value` without its leading and trailing HTTP whitespace (fetch/#concept-header-value-normalize).
PrStringView prFetchNormalizeHeaderValue(PrStringView value);

// Returns true if a script may not set the header on a request (fetch/#forbidden-request-header), such as Host or
// Cookie, or an X-HTTP-Method-Override that names a forbidden method.
bool prFetchIsForbiddenRequestHeader(PrStringView name, PrStringView value);

// Returns true if a script may not set or read the header on a response: Set-Cookie and Set-Cookie2
// (fetch/#forbidden-response-header-name).
bool prFetchIsForbiddenResponseHeaderName(PrStringView name);

// Returns true if a request may send the header to another origin without a preflight
// (fetch/#cors-safelisted-request-header).
bool prFetchIsCorsSafelistedRequestHeader(PrStringView name, PrStringView value);

// Returns true if `name` is Accept, Accept-Language, Content-Language or Content-Type
// (fetch/#no-cors-safelisted-request-header-name).
bool prFetchIsNoCorsSafelistedRequestHeaderName(PrStringView name);

// An owned list of headers, for fetchers that need to keep headers. It copies the names and values, keeps them in the
// order they were added, and hands them out as views, which remain valid until the list changes.
typedef struct PrFetchHeaderList PrFetchHeaderList;

// Creates an empty header list, or frees one.
PrFetchHeaderList* prFetchHeaderListCreate(void);
void prFetchHeaderListDestroy(PrFetchHeaderList* PR_NULLABLE headers);

// Adds a copy of one header, or of each of `count` headers.
void prFetchHeaderListAdd(PrFetchHeaderList* headers, PrStringView name, PrStringView value);
void prFetchHeaderListAppend(PrFetchHeaderList* headers, const PrFetchHeader* PR_NULLABLE items, uint32_t count);

// Removes every header named `name`, in any case, and keeps the others in order.
void prFetchHeaderListRemove(PrFetchHeaderList* headers, PrStringView name);

// Removes every header, keeping the allocated storage.
void prFetchHeaderListClear(PrFetchHeaderList* headers);

// Returns the number of headers, and the headers in order, or null if there are none.
uint32_t prFetchHeaderListCount(const PrFetchHeaderList* headers);
const PrFetchHeader* PR_NULLABLE prFetchHeaderListItems(const PrFetchHeaderList* headers);

// Returns the value of the first header named `name`, or the null view if there is none.
PrStringView prFetchHeaderListFind(const PrFetchHeaderList* headers, PrStringView name);

// Returns the values of the headers in `headers` named `name`, combined as getting a header combines them
// (fetch/#concept-header-list-get), or the null string if there are none. The caller releases the string with
// prRawStringReset.
PrRawString prFetchHeaderListCombined(const PrFetchHeader* PR_NULLABLE headers, uint32_t count, PrStringView name);

// Extracts a MIME type (fetch/#concept-header-extract-mime-type) from `values`, the values of the Content-Type headers
// combined, or the null view if there are none. The result is the last value that parses as a MIME type other than */*.
// If it has no charset, it takes the charset of the preceding values with the same essence. Writes the type to `*out`
// and returns true. Returns false, and writes null, if no value parses.
bool prFetchExtractMimeType(PrStringView values, PrMimeType* PR_NULLABLE* PR_NONNULL out);

// Returns true if `scheme` is a local scheme (fetch/#local-scheme): about, blob or data.
bool prFetchSchemeIsLocal(PrStringView scheme);

// Returns true if `scheme` is a fetch scheme (fetch/#fetch-scheme): a local scheme, file, http or https. A fetch of a
// URL of any other scheme is a network error (fetch/#scheme-fetch).
bool prFetchSchemeIsFetch(PrStringView scheme);

// Returns true if the response opts out of sniffing (fetch/#determine-nosniff), which it does if the first value is
// nosniff. `value` holds the values of the X-Content-Type-Options headers combined, or is the null view if there are
// none.
bool prFetchIsNoSniff(PrStringView value);

// Returns true if main fetch (fetch/#main-fetch) turns the response to a request for `destination` into a network error
// because of its MIME type. A script is blocked if its type is an audio, image or video type or text/csv
// (fetch/#should-response-to-request-be-blocked-due-to-mime-type?). If the response opts out of sniffing, a script is
// also blocked unless its type is a JavaScript MIME type, and a style sheet unless its type is text/css
// (fetch/#should-response-to-request-be-blocked-due-to-nosniff?). `type` is the type that the response's Content-Type
// headers give (prFetchExtractMimeType), or null if they give none. `noSniff` is the result of prFetchIsNoSniff.
bool prFetchIsBlockedByMimeType(PrFetchDestination destination, const PrMimeType* PR_NULLABLE type, bool noSniff);

// Returns true if a no-cors request may carry the header (fetch/#no-cors-safelisted-request-header): a
// no-CORS-safelisted name with a value that is CORS-safelisted.
bool prFetchIsNoCorsSafelistedRequestHeader(PrStringView name, PrStringView value);

// Returns true if a CORS response reveals the header to a script (fetch/#concept-filtered-response-cors): a
// CORS-safelisted response-header name (fetch/#cors-safelisted-response-header-name), or one of the names that
// `exposed`, the value of the response's Access-Control-Expose-Headers, lists. A `*` in the list names every header
// unless the request's credentials mode is Include.
bool prFetchIsCorsExposedHeader(PrStringView name, PrStringView exposed, PrFetchCredentials credentials);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
