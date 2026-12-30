// Native hosting of HTML documents.
//
// html - https://html.spec.whatwg.org/multipage/document-sequences.html

#include "pr/html_page.h"
#include "html/src/html_page.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/assert.h"
#include "pr/base64.h"
#include "pr/charset.h"
#include "pr/css.h"
#include "pr/css_animations.h"
#include "pr/css_intersection_observer.h"
#include "pr/css_presentation.h"
#include "pr/dom_xml.h"
#include "pr/float.h"
#include "pr/image.h"
#include "pr/image_texture_source.h"
#include "pr/mime.h"
#include "pr/mime_sniff.h"
#include "pr/net.h"
#include "pr/string_ops.h"
#include "pr/string_trim.h"
#include "pr/svg.h"
#include "pr/svg_element.h"
#include "pr/svg_render.h"
#include "pr/text_buffer.h"
#include "pr/text_font.h"
#include "pr/time.h"
#include "pr/url.h"
#include "pr/url_data.h"
#include "pr/url_percent.h"

#include "css/src/css_font_face.h"
#include "css/src/css_hints.h"
#include "css/src/css_presentation.h"
#include "css/src/css_presentation_hooks.h"
#include "css/src/css_root.h"
#include "css/src/css_serialize.h"
#include "css/src/css_view.h"
#include "dom/src/dom_agent.h"
#include "dom/src/dom_attribute.h"
#include "dom/src/dom_custom.h"
#include "dom/src/dom_element_state.h"
#include "dom/src/dom_microsyntax.h"
#include "dom/src/dom_resource.h"
#include "html/src/html_canvas.h"
#include "html/src/html_document.h"
#include "html/src/html_form_submission.h"
#include "html/src/html_forms.h"
#include "html/src/html_history.h"
#include "html/src/html_image.h"
#include "html/src/html_image_source.h"
#include "html/src/html_link.h"
#include "html/src/html_markdown.h"
#include "html/src/html_media.h"
#include "html/src/html_parser.h"
#include "html/src/html_pdf.h"
#include "html/src/html_render_blocking.h"
#include "html/src/html_svg_image.h"
#include "html/src/html_window.h"
#include "html/src/html_xml.h"
#include "svg/src/svg_render.h"

namespace pr_impl {

// A script prepared to run (html/#prepare-the-script-element). It holds its element (domNodeHold). An external script
// whose fetch failed has the null string as its source.
struct PreparedScript {
    PrDomElement* element;
    PrRawString source;
    PrRawString url;
    PrRawString baseUrl;
    PrHtmlScriptKind kind;
    bool external;
    bool ready;                 // html/#ready-to-be-parser-executed: its source is available, or its fetch failed
    bool fetching;              // true while a fetch of its source refers to it
    bool released;              // true once nothing waits for it to run; its fetch frees it when answered
    bool moduleFailed;          // a module script's graph failed to fetch, as it stood once the script was ready
    HtmlModuleIndex module;     // a module script's module, the root of its graph
    uint32_t line;
    uint32_t column;
    PrCharset charset;          // the charset that decodes an external script, unless its response names another
};

namespace {

// Returns true if the document's content type is Markdown's (RFC 7763). A Markdown document is an HTML document that
// the context builds from the Markdown, and it runs no script.
bool isMarkdownDocument(const PrDomDocument* document) {
    return prRawStringView(&document->contentType) == "text/markdown";
}

// Returns the element that shows a resource of MIME type `essence` in a media document (html/#read-media), or
// PrDomTag_Unknown if the resource is not an image, a video or an audio resource. An XML MIME type, such as an SVG
// image's, is never media, since the XML parser loads it as a document.
PrDomTag mediaHostOf(PrStringView essence) {
    if (prMimeTypeIsXml(essence))
        return PrDomTag_Unknown;
    if (prAsciiStartsWithFold(essence, "image/"))
        return PrDomTag_Img;
    if (prAsciiStartsWithFold(essence, "video/"))
        return PrDomTag_Video;
    if (prAsciiStartsWithFold(essence, "audio/"))
        return PrDomTag_Audio;
    return PrDomTag_Unknown;
}

// How a browsing context shows a response of a MIME type (html/#loading-a-document).
enum {
    HtmlLoadKind_Html,
    HtmlLoadKind_Xml,
    HtmlLoadKind_Markdown, // an HTML document built from the Markdown (isMarkdownDocument)
    HtmlLoadKind_Text,     // html/#read-text
    HtmlLoadKind_Media,    // html/#read-media
    HtmlLoadKind_Pdf,      // the PDF viewer's document (html/#navigate-ua-inline, html_pdf.h)
    HtmlLoadKind_HandOff,  // not shown: handed off to external software (html/#hand-off-to-external-software)
};
typedef uint8_t HtmlLoadKind;

// Returns how a browsing context shows a response of the MIME type `type` (html/#loading-a-document). A PDF shows in
// the engine's PDF viewer, as its PDF viewer supported is true (html/#pdf-viewer-supported). A type that the engine
// does not render is handed off, and the context keeps its document. No type, or one that mimesniff counts as unknown
// (mimesniff/#mime-type-sniffing-algorithm), is HTML.
HtmlLoadKind loadKindOf(PrStringView type) {
    PrStringView essence = prMimeTypeEssenceFromString(type);
    if (essence.size == 0 || prAsciiEqualsFold(essence, "text/html") || prAsciiEqualsFold(essence, "unknown/unknown") ||
            prAsciiEqualsFold(essence, "application/unknown") || essence == "*/*")
        return HtmlLoadKind_Html;
    if (prAsciiEqualsFold(essence, "text/markdown"))
        return HtmlLoadKind_Markdown;
    if (prMimeTypeIsXml(essence))
        return HtmlLoadKind_Xml;
    if (prMimeTypeIsJavaScript(essence) || prMimeTypeIsJson(essence) || prAsciiEqualsFold(essence, "text/css") ||
            prAsciiEqualsFold(essence, "text/plain") || prAsciiEqualsFold(essence, "text/vtt"))
        return HtmlLoadKind_Text;
    if (mediaHostOf(essence) != PrDomTag_Unknown)
        return HtmlLoadKind_Media;
    if (htmlIsPdfMimeType(essence))
        return HtmlLoadKind_Pdf;
    return HtmlLoadKind_HandOff;
}

// Returns the options that parse Markdown of the content type `type`. Its variant parameter (RFC 7763) chooses
// CommonMark alone for `CommonMark` and GFM's extensions for `GFM`, compared without regard to case. Any other variant,
// or none, is parsed with the extensions that GitHub renders and front matter, which a Markdown file can lead with, as
// GitHub and static site generators read it, and which can give the document its title and its language.
PrMarkdownOptions markdownOptionsOf(PrStringView type) {
    PrMarkdownOptions options = prMarkdownOptionsDefault();
    options.extensions |= PrMarkdownExtensionFlag_FrontMatter;
    PrMimeType* parsed = nullptr;
    PrStringView variant{nullptr, 0};
    if (prMimeTypeCreate(type, &parsed) && prMimeTypeParameter(parsed, "variant", &variant)) {
        if (prAsciiEqualsFold(variant, "CommonMark"))
            options.extensions = 0;
        else if (prAsciiEqualsFold(variant, "GFM"))
            options.extensions = PrMarkdownExtensionFlag_Gfm;
    }
    prMimeTypeDestroy(parsed);
    return options;
}

// Frees the builder of a Markdown document whose load streams, if there is one.
void dropMarkdown(PrHtmlPage* page) {
    if (page->markdown == nullptr)
        return;
    htmlMarkdownBuilderReset(page->markdown);
    prMemoryFree(page->markdown);
    page->markdown = nullptr;
}

// Writes the script's type, as html/#prepare-the-script-element determines it, to `out`. Returns false for a type that
// does not run, which makes the element a data block.
bool scriptKind(const PrDomElement* element, PrHtmlScriptKind* out) {
    PrStringView type = domAttributeValue(element, "type");
    PrStringView language = domAttributeValue(element, "language");
    *out = PrHtmlScriptKind_Classic;
    if (type.data != nullptr ? type.size == 0 : language.size == 0)
        return true;
    if (type.data == nullptr) {
        // The language attribute names the subtype of a text/ type.
        PrTextBuffer named = {};
        prTextBufferAppend(&named, "text/");
        prTextBufferAppend(&named, language);
        bool javaScript = prMimeTypeIsJavaScript(prTextBufferView(&named));
        prTextBufferReset(&named);
        return javaScript;
    }
    type = prStringTrim(type);
    if (prMimeTypeIsJavaScript(type))
        return true;
    *out = PrHtmlScriptKind_Module;
    return prAsciiEqualsFold(type, "module");
}

// Returns true if the document's load event waits for a fetch for `destination` (html/#delay-the-load-event). A font
// that a style or document.fonts asks for while the document loads holds its load event, so that a script that runs at
// load sees the fonts that the document started loading.
bool delaysLoad(DomFetchDestination destination) {
    return destination != DomFetchDestination_Media && destination != DomFetchDestination_Empty;
}

// Returns true if a fetch for `destination` loads a document into a navigable, as a navigation does: a frame's, an
// iframe's, an object's or an embed's document, or a document that a link preloads.
bool navigates(DomFetchDestination destination) {
    return destination == DomFetchDestination_Document || destination == DomFetchDestination_Frame ||
        destination == DomFetchDestination_Iframe || destination == DomFetchDestination_Object ||
        destination == DomFetchDestination_Embed;
}

void advance(PrHtmlPage* page);
void queueAdvance(PrHtmlPage* page);

// Takes the fetch out of its context's list.
void unlinkFetch(HtmlFetch* fetch) {
    PrHtmlPage* page = fetch->page;
    if (page == nullptr)
        return;
    if (fetch->previous != nullptr)
        fetch->previous->next = fetch->next;
    else
        page->fetches = fetch->next;
    if (fetch->next != nullptr)
        fetch->next->previous = fetch->previous;
    fetch->next = nullptr;
    fetch->previous = nullptr;
    if (fetch->delaysLoad)
        --page->delayingFetches;
    fetch->page = nullptr;
}

void resetHeaders(RawArray<HtmlFetchHeader>* headers) {
    for (uint32_t i = 0; i < headers->count; ++i) {
        prRawStringReset(&headers->data[i].name);
        prRawStringReset(&headers->data[i].value);
    }
    headers->reset();
}

// Releases a reference to the fetch, and frees it with the last one.
void releaseFetch(HtmlFetch* fetch) {
    if (fetch->references.fetchSub(1) != 1)
        return;
    prRawStringReset(&fetch->url);
    prRawStringReset(&fetch->origin);
    prRawStringReset(&fetch->referrer);
    prRawStringReset(&fetch->method);
    resetHeaders(&fetch->requestHeaders);
    prRawStringReset(&fetch->urlAuthorization);
    fetch->requestBody.reset();
    resetHeaders(&fetch->responseHeaders);
    fetch->body.reset();
    prRawStringReset(&fetch->contentType);
    prRawStringReset(&fetch->contentLanguage);
    prRawStringReset(&fetch->contentEncoding);
    prRawStringReset(&fetch->serverTiming);
    prRawStringReset(&fetch->sentReferrer);
    prRawStringReset(&fetch->responseReferrerPolicy);
    prRawStringReset(&fetch->responseEmbedderPolicy);
    prRawStringReset(&fetch->responseUrl);
    prMutexReset(&fetch->lock);
    prMemoryFree(fetch);
}

// Passes a script's fetch's response to its callback, filtered as its type says (fetch/#concept-filtered-response).
void completeScriptFetch(HtmlFetch* fetch) {
    PrFetchResult response{.status = fetch->status, .type = fetch->responseType};
    RawArray<PrFetchHeader> headers;
    PrTextBuffer exposed = {};
    bool opaque = fetch->responseType == PrFetchResponseType_Opaque ||
        fetch->responseType == PrFetchResponseType_OpaqueRedirect;
    if (fetch->status == PrStatus_Ok && !opaque) {
        // A CORS response exposes the headers that its Access-Control-Expose-Headers lines list, together.
        for (uint32_t i = 0; i < fetch->responseHeaders.count; ++i) {
            const HtmlFetchHeader& header = fetch->responseHeaders.data[i];
            if (prAsciiEqualsFold(prRawStringView(&header.name), "access-control-expose-headers")) {
                if (prTextBufferView(&exposed).size != 0)
                    prTextBufferAppend(&exposed, ", ");
                prTextBufferAppend(&exposed, prRawStringView(&header.value));
            }
        }
        for (uint32_t i = 0; i < fetch->responseHeaders.count; ++i) {
            PrStringView name = prRawStringView(&fetch->responseHeaders.data[i].name);
            bool shown;
            if (fetch->responseType == PrFetchResponseType_Cors)
                shown = prFetchIsCorsExposedHeader(name, prTextBufferView(&exposed), fetch->credentials);
            else
                shown = !prFetchIsForbiddenResponseHeaderName(name);
            if (shown)
                headers.push(PrFetchHeader{name, prRawStringView(&fetch->responseHeaders.data[i].value)});
        }
        response.responseStatus = fetch->responseStatus;
        response.url = prRawStringView(&fetch->responseUrl);
        response.headers = headers.data;
        response.headerCount = headers.count;
        response.body = PrByteView{
            fetch->body.data != nullptr ? fetch->body.data : reinterpret_cast<const uint8_t*>(""),
            fetch->body.count,
        };
    }
    fetch->scriptDone(fetch->data, &response);
    headers.reset();
    prTextBufferReset(&exposed);
}

HtmlResourceReport reportOf(const HtmlFetch* fetch) {
    return HtmlResourceReport{
        .url = prRawStringView(&fetch->url),
        .initiator = fetch->initiator,
        .timing = fetch->timing,
        .requested = fetch->requested,
        .responseType = fetch->responseType,
        .responseStatus = fetch->responseStatus,
        .contentType = prRawStringView(&fetch->contentType),
        .contentEncoding = prRawStringView(&fetch->contentEncoding),
        .serverTiming = prRawStringView(&fetch->serverTiming),
        .sentReferrer = prRawStringView(&fetch->sentReferrer),
        .error = fetch->error,
    };
}

// Reports the finished fetch to the timeline of its window, as a network error if a policy blocked it
// (fetch/#fetch-finale). The container of a document that a redirect brought from another origin learns nothing of its
// response.
void reportFetch(HtmlFetch* fetch) {
    PrHtmlPage* page = fetch->page;
    bool fetched = fetch->responseStatus != 0 || fetch->error != PrNetError_None;
    if (page == nullptr || fetch->fetcher == nullptr || !fetched)
        return;
    HtmlResourceReport report = reportOf(fetch);
    if (navigates(fetch->destination) && fetch->timing.crossOriginRedirect)
        report.responseType = PrFetchResponseType_Opaque;
    htmlPerformanceMarkResource(page->window, &report);
}

// Frees the body of a fetch, which its blob took (completeFetch).
void freeBody(void* PR_NULLABLE, PrByteView bytes) {
    prMemoryFree(const_cast<uint8_t*>(bytes.data));
}

// Frees the decoded body of a data: URL, which its blob took (startFetch).
void freeDataBody(void* PR_NULLABLE context, PrByteView) {
    PrRawString* body = static_cast<PrRawString*>(context);
    prRawStringReset(body);
    prMemoryFree(body);
}

// Returns true if the document of the page's window has the origin of `url`, the URL of a response, or false for the
// null view or a URL that does not parse.
bool isSameOriginAs(const PrHtmlPage* page, PrStringView url) {
    PrUrl* parsed = nullptr;
    bool same = url.data != nullptr && prUrlCreate(url, nullptr, PrCharset_Utf8, &parsed) == PrStatus_Ok &&
        htmlWindowIsSameOriginAsUrl(page->window, parsed);
    prUrlDestroy(parsed);
    return same;
}

// Passes the response to the fetch's callback, and releases the agent's reference.
void completeFetch(HtmlFetch* fetch) {
    PrHtmlPage* page = fetch->page;
    reportFetch(fetch);
    unlinkFetch(fetch);
    if (fetch->scriptDone != nullptr) {
        if (!fetch->cancelled)
            completeScriptFetch(fetch);
        releaseFetch(fetch);
        return;
    }
    // The body that the fetch read becomes a blob without a copy, which a receiver that keeps it retains.
    const PrBlob* body = nullptr;
    if (fetch->status == PrStatus_Ok) {
        body = prBlobCreate(PrByteView{fetch->body.data, fetch->body.count}, freeBody, nullptr);
        fetch->body = RawArray<uint8_t>{};
    }
    DomFetchResult result{
        .status = fetch->status,
        .responseStatus = fetch->responseStatus,
        .body = body,
        .contentType = prRawStringView(&fetch->contentType),
        .contentLanguage = prRawStringView(&fetch->contentLanguage),
        .url = prRawStringView(&fetch->responseUrl),
        .opaque = fetch->responseType == PrFetchResponseType_Opaque,
        .sameOrigin = page != nullptr && isSameOriginAs(page, prRawStringView(&fetch->responseUrl)),
        .sniffFlags = fetch->sniffFlags,
    };
    // A frame's document, which the callback may commit, takes the timing and the policies of this fetch
    // (documentFetchReport, referrerPolicyOfFetch, embedderPolicyOfFetch).
    if (page != nullptr)
        page->completingFetch = fetch;
    fetch->done(fetch->data, &result);
    if (page != nullptr)
        page->completingFetch = nullptr;
    prBlobRelease(body);
    releaseFetch(fetch);
}

// The task that passes the response to the fetch's callback, then runs whatever the response made ready.
void completeFetchTask(void* data) {
    HtmlFetch* fetch = static_cast<HtmlFetch*>(data);
    PrHtmlPage* page = fetch->page;
    completeFetch(fetch);
    if (page != nullptr)
        advance(page);
}

// Ends a fetch on the loop, once. Stops it if it still runs.
void endOnLoop(HtmlFetch* fetch) {
    fetch->loopDone = true;
    prFetchDestroy(fetch->fetch);
    fetch->fetch = nullptr;
}

// Cancels a dropped fetch on the loop, with the agent's reference, which the browsing context handed to this task.
void cancelOnLoop(void* PR_NULLABLE data) {
    HtmlFetch* fetch = static_cast<HtmlFetch*>(data);
    if (!fetch->loopDone) {
        endOnLoop(fetch);
        releaseFetch(fetch);
    }
    releaseFetch(fetch);
}

// Drops a fetch whose response will not be used, and tells its callback's data so. A fetch whose response arrived has a
// task of the window, which this is the drop of. Otherwise the agent's reference goes to the task that the loop posted,
// or to a task that cancels the fetch on the loop.
void dropFetch(void* data) {
    HtmlFetch* fetch = static_cast<HtmlFetch*>(data);
    unlinkFetch(fetch);
    if (fetch->drop != nullptr)
        fetch->drop(fetch->data);
    if (fetch->scriptDone != nullptr && !fetch->cancelled) {
        PrFetchResult lost{.status = PrStatus_Lost};
        fetch->scriptDone(fetch->data, &lost);
    }
    if (fetch->answered) {
        releaseFetch(fetch);
        return;
    }
    prMutexLock(&fetch->lock);
    fetch->dropped = true;
    bool posted = fetch->posted;
    prMutexUnlock(&fetch->lock);
    // A keepalive request runs to its end, and the loop then releases the agent's reference (finishOnLoop).
    if (!posted && !fetch->keepalive)
        prNetPost(prFetchNetworkNet(fetch->fetcher), cancelOnLoop, fetch);
}

// Drops every fetch that the context waits for and whose response has not arrived. A fetch whose response arrived
// belongs to its task, which drops it when the window's tasks are cleared.
void dropFetches(PrHtmlPage* page) {
    HtmlFetch* fetch = page->fetches;
    while (fetch != nullptr) {
        HtmlFetch* next = fetch->next;
        if (!fetch->answered)
            dropFetch(fetch);
        fetch = next;
    }
}

// Receives on the agent's thread the fetch that the loop posted, and queues the task of the window that uses its
// response. A fetch that the browsing context dropped is released.
void fetchArrived(void* PR_NULLABLE data) {
    HtmlFetch* fetch = static_cast<HtmlFetch*>(data);
    if (fetch->page == nullptr) {
        releaseFetch(fetch);
        return;
    }
    fetch->answered = true;
    htmlWindowQueueTask(fetch->page->window, completeFetchTask, fetch, dropFetch);
}

// Ends the fetch on the loop with `status`, and posts it to the agent unless the browsing context dropped it. Then
// releases the loop's reference.
void finishOnLoop(HtmlFetch* fetch, PrStatus status) {
    endOnLoop(fetch);
    fetch->status = status;
    prMutexLock(&fetch->lock);
    bool dropped = fetch->dropped;
    if (!dropped) {
        fetch->posted = true;
        prDomAgentPost(fetch->agent, fetchArrived, fetch);
    }
    prMutexUnlock(&fetch->lock);
    // A dropped keepalive request was not cancelled, so the agent's reference comes back here.
    if (dropped && fetch->keepalive)
        releaseFetch(fetch);
    releaseFetch(fetch);
}

// Returns true if a response to a fetch for `destination` is a network error unless its status is ok
// (fetch/#ok-status): a script's (html/#fetch-a-classic-script), a style sheet's (html/#link-type-stylesheet) or a
// font's (css-fonts-4/#font-fetching-requirements).
bool needsOkStatus(DomFetchDestination destination) {
    return destination == DomFetchDestination_Script || destination == DomFetchDestination_Style ||
        destination == DomFetchDestination_Font;
}

// The most bytes of a response's body that a fetch holds. The body is held whole until the response ends, so a larger
// one fails the fetch as a network error rather than grow without bound.
constexpr uint32_t kMaxBodyBytes = 1u << 30;

// Appends what the response's body has ready to the fetch's. Returns false, and appends nothing more, once the body
// would pass kMaxBodyBytes.
bool readBody(HtmlFetch* fetch, PrFetch* handle) {
    uint8_t chunk[16 * 1024];
    for (size_t got = prFetchRead(handle, chunk, sizeof(chunk)); got != 0; got =
            prFetchRead(handle, chunk, sizeof(chunk))) {
        if (got > kMaxBodyBytes - fetch->body.count)
            return false;
        fetch->body.append(chunk, uint32_t(got));
    }
    return true;
}

// The metadata of a response that sniffing reads (mimesniff/#handling-a-resource): the serialized MIME type that its
// Content-Type headers give, or the null string, and its sniffing flags.
struct ResponseMime {
    PrRawString type;
    PrMimeSniffFlags sniffFlags;
};

// Returns the metadata of the response that `fetch` received. The check-for-apache-bug flag reads only the last
// Content-Type header (mimesniff/#check-for-apache-bug-flag).
ResponseMime responseMimeOf(const PrFetch* fetch) {
    ResponseMime mime{};
    PrMimeType* type = nullptr;
    if (prFetchResponseMimeType(fetch, &type))
        mime.type = prMimeTypeSerialize(type);
    prMimeTypeDestroy(type);
    PrRawString options = prFetchHeaderCombined(fetch, "x-content-type-options");
    if (prFetchIsNoSniff(prRawStringView(&options)))
        mime.sniffFlags |= PrMimeSniffFlag_NoSniff;
    prRawStringReset(&options);
    PrStringView last{nullptr, 0};
    uint32_t count = prFetchHeaderCount(fetch);
    for (uint32_t i = 0; i < count; ++i) {
        PrFetchHeader header = prFetchHeader(fetch, i);
        if (prAsciiEqualsFold(header.name, "content-type"))
            last = header.value;
    }
    if (last.data != nullptr && prMimeSniffIsApacheBugType(last))
        mime.sniffFlags |= PrMimeSniffFlag_CheckForApacheBug;
    return mime;
}

// Returns the URL and policy headers of the response that `fetch` received.
HtmlNavigationResponse navigationResponseOf(PrFetch* fetch) {
    return HtmlNavigationResponse{
        .url = prRawStringCopy(prFetchUrl(fetch)),
        .openerPolicy = prFetchHeaderCombined(fetch, "cross-origin-opener-policy"),
        .embedderPolicy = prFetchHeaderCombined(fetch, "cross-origin-embedder-policy"),
        .resourcePolicy = prFetchHeaderCombined(fetch, "cross-origin-resource-policy"),
    };
}

// Returns the embedder policy of the frame document that `response` creates (htmlDocumentEmbedderPolicy), whose
// container's document has `parentPolicy`, and whose navigation a document with `initiatorPolicy` started. `secure` is
// the secureness of the container's environment, which a nested document shares. A response whose URL does not parse
// creates no document, and gets `initiatorPolicy`.
PrFetchEmbedderPolicy responseEmbedderPolicy(const HtmlNavigationResponse& response,
        PrFetchEmbedderPolicy initiatorPolicy, PrFetchEmbedderPolicy parentPolicy, bool secure) {
    PrUrl* url = nullptr;
    if (prUrlCreate(prRawStringView(&response.url), nullptr, PrCharset_Utf8, &url) != PrStatus_Ok)
        return initiatorPolicy;
    PrFetchEmbedderPolicy policy = htmlDocumentEmbedderPolicy(url, prRawStringView(&response.embedderPolicy),
        initiatorPolicy, parentPolicy, secure);
    prUrlDestroy(url);
    return policy;
}

// Returns true if the cross-origin resource policy check allows a frame whose container has `origin` and the embedder
// policy `policy` to show `response`. html/#populating-a-session-history-entry runs the check for each HTTP(S)
// response.
bool nestedResponseAllowed(PrStringView origin, PrFetchEmbedderPolicy policy, const HtmlNavigationResponse& response) {
    PrStringView url = prRawStringView(&response.url);
    if (!prStringStartsWith(url, "http:") && !prStringStartsWith(url, "https:"))
        return true;
    PrFetchCorpCheckDesc desc{
        .origin = origin,
        .embedderPolicy = policy,
        .url = url,
        .policy = prRawStringView(&response.resourcePolicy),
        .flags = PrFetchCorpCheckFlag_ForNavigation,
    };
    return prFetchCrossOriginResourcePolicyAllows(&desc);
}

// Receives the fetch's events on the loop.
void fetchEvent(void* PR_NULLABLE context, PrFetch* handle, PrFetchEvent event) {
    HtmlFetch* fetch = static_cast<HtmlFetch*>(context);
    // A frame document that its container fetches is refused if the container's embedder policy forbids it.
    bool frame = fetch->mode == PrFetchMode_Navigate && navigates(fetch->destination);
    if (frame && (event == PrFetchEvent_Response || event == PrFetchEvent_Redirect)) {
        HtmlNavigationResponse response = navigationResponseOf(handle);
        bool allowed = nestedResponseAllowed(prRawStringView(&fetch->origin), fetch->embedderPolicy, response);
        if (allowed && event == PrFetchEvent_Response) {
            PrFetchEmbedderPolicy policy =
                responseEmbedderPolicy(response, fetch->embedderPolicy, fetch->embedderPolicy, fetch->secureClient);
            allowed = !prFetchEmbedderPolicyIsolates(fetch->embedderPolicy) || prFetchEmbedderPolicyIsolates(policy);
        }
        prRawStringReset(&response.url);
        prRawStringReset(&response.openerPolicy);
        prRawStringReset(&response.embedderPolicy);
        prRawStringReset(&response.resourcePolicy);
        if (!allowed) {
            fetch->timing = prFetchTiming(handle);
            fetch->error = PrNetError_Blocked;
            finishOnLoop(fetch, PrStatus_Io);
            return;
        }
    }
    switch (event) {
        case PrFetchEvent_Response: {
            ResponseMime mime = responseMimeOf(handle);
            fetch->contentType = mime.type;
            fetch->sniffFlags = mime.sniffFlags;
            fetch->contentLanguage = prFetchHeaderCombined(handle, "content-language");
            fetch->contentEncoding = prFetchHeaderCombined(handle, "content-encoding");
            fetch->serverTiming = prFetchHeaderCombined(handle, "server-timing");
            fetch->responseReferrerPolicy = prFetchHeaderCombined(handle, "referrer-policy");
            fetch->responseEmbedderPolicy = prFetchHeaderCombined(handle, "cross-origin-embedder-policy");
            if (prFetchSentReferrer(handle).data != nullptr)
                fetch->sentReferrer = prRawStringCopy(prFetchSentReferrer(handle));
            fetch->responseUrl = prRawStringCopy(prFetchUrl(handle));
            fetch->responseType = prFetchResponseType(handle);
            if (fetch->scriptDone != nullptr) {
                uint32_t count = prFetchHeaderCount(handle);
                for (uint32_t i = 0; i < count; ++i) {
                    PrFetchHeader header = prFetchHeader(handle, i);
                    HtmlFetchHeader copied = {prRawStringCopy(header.name), prRawStringCopy(header.value)};
                    fetch->responseHeaders.push(copied);
                }
            }
            break;
        }
        case PrFetchEvent_Readable:
            if (!readBody(fetch, handle)) {
                fetch->timing = prFetchTiming(handle);
                finishOnLoop(fetch, PrStatus_Limit);
            }
            break;
        case PrFetchEvent_End: {
            if (!readBody(fetch, handle)) {
                fetch->timing = prFetchTiming(handle);
                finishOnLoop(fetch, PrStatus_Limit);
                break;
            }
            fetch->responseStatus = prFetchStatus(handle);
            fetch->timing = prFetchTiming(handle);
            bool ok = prFetchIsOkStatus(fetch->responseStatus);
            finishOnLoop(fetch, ok || !needsOkStatus(fetch->destination) ? PrStatus_Ok : PrStatus_NotFound);
            break;
        }
        case PrFetchEvent_Fail:
            fetch->timing = prFetchTiming(handle);
            fetch->error = prFetchError(handle);
            finishOnLoop(fetch, PrStatus_Io);
            break;
        case PrFetchEvent_Redirect:
            break;
    }
}

PrFetchDestination fetchDestinationOf(DomFetchDestination destination) {
    switch (destination) {
        case DomFetchDestination_Document:
            return PrFetchDestination_Document;
        case DomFetchDestination_Frame:
            return PrFetchDestination_Frame;
        case DomFetchDestination_Iframe:
            return PrFetchDestination_Iframe;
        case DomFetchDestination_Script:
            return PrFetchDestination_Script;
        case DomFetchDestination_Style:
            return PrFetchDestination_Style;
        case DomFetchDestination_Image:
            return PrFetchDestination_Image;
        case DomFetchDestination_Font:
            return PrFetchDestination_Font;
        case DomFetchDestination_Media:
            return PrFetchDestination_Media;
        case DomFetchDestination_Empty:
            return PrFetchDestination_Empty;
        case DomFetchDestination_Json:
            return PrFetchDestination_Json;
        case DomFetchDestination_Object:
            return PrFetchDestination_Object;
        case DomFetchDestination_Embed:
            return PrFetchDestination_Embed;
    }
    return PrFetchDestination_Object;
}

// Starts the fetch on the loop. A fetch that the browsing context dropped first is left to its cancel task.
void beginOnLoop(void* PR_NULLABLE data) {
    HtmlFetch* fetch = static_cast<HtmlFetch*>(data);
    prMutexLock(&fetch->lock);
    bool dropped = fetch->dropped;
    prMutexUnlock(&fetch->lock);
    // A dropped fetch is left to its cancel task, except a keepalive request, which is sent all the same.
    if (dropped && !fetch->keepalive)
        return;
    RawArray<PrFetchHeader> headers;
    for (uint32_t i = 0; i < fetch->requestHeaders.count; ++i) {
        const HtmlFetchHeader& header = fetch->requestHeaders.data[i];
        headers.push(PrFetchHeader{prRawStringView(&header.name), prRawStringView(&header.value)});
    }
    PrFetchRequestDesc desc{
        .url = prRawStringView(&fetch->url),
        .method = prRawStringView(&fetch->method),
        .headers = headers.data,
        .headerCount = headers.count,
        .body = PrByteView{fetch->requestBody.data, fetch->requestBody.count},
        .destination = fetchDestinationOf(fetch->destination),
        .mode = fetch->mode,
        .credentials = fetch->credentials,
        .redirect = fetch->redirect,
        .origin = prRawStringView(&fetch->origin),
        .referrer = prRawStringView(&fetch->referrer),
        .referrerPolicy = fetch->referrerPolicy,
        .embedderPolicy = fetch->embedderPolicy,
        .authorization = prRawStringView(&fetch->urlAuthorization),
    };
    PrStatus status = prFetchCreate(fetch->fetcher, &desc, fetchEvent, fetch, &fetch->fetch);
    headers.reset();
    if (status != PrStatus_Ok)
        finishOnLoop(fetch, PrStatus_InvalidData);
}

// How a browsing context fetches a resource: what the request sends, and to whom
// (html/#create-a-potential-cors-request), and whether its document's load event waits for the response.
struct FetchSettings {
    PrFetchMode mode;
    PrFetchCredentials credentials;
    bool delaysLoad;
};

// Returns the settings of a fetch for `destination` whose CORS settings are `cors`. A frame's or an object's document
// is fetched as a navigation. Any other resource is fetched without CORS for No CORS, and with CORS otherwise, with
// credentials for the request's own origin for Anonymous and for any origin for Use Credentials
// (html/#cors-settings-attribute-credentials-mode).
FetchSettings fetchSettingsOf(DomFetchDestination destination, DomCorsSettings cors) {
    FetchSettings settings{PrFetchMode_NoCors, PrFetchCredentials_Include, delaysLoad(destination)};
    if (navigates(destination)) {
        settings.mode = PrFetchMode_Navigate;
        return settings;
    }
    switch (cors) {
        case DomCorsSettings_NoCors:
            break;
        case DomCorsSettings_Anonymous:
            settings.mode = PrFetchMode_Cors;
            settings.credentials = PrFetchCredentials_SameOrigin;
            break;
        case DomCorsSettings_UseCredentials:
            settings.mode = PrFetchMode_Cors;
            break;
    }
    return settings;
}

// Returns the CORS settings that the element's crossorigin attribute names.
DomCorsSettings corsOf(const PrDomElement* element) {
    return domCorsSettings(domAttributeValue(element, "crossorigin"));
}

// Returns the settings of the fetch of a script of `kind` for `element`. A module script is fetched with CORS whatever
// its element's CORS settings (html/#fetch-a-single-module-script), with No CORS acting as Anonymous.
FetchSettings scriptSettingsOf(const PrDomElement* element, PrHtmlScriptKind kind) {
    DomCorsSettings cors = corsOf(element);
    if (kind == PrHtmlScriptKind_Module && cors == DomCorsSettings_NoCors)
        cors = DomCorsSettings_Anonymous;
    return fetchSettingsOf(DomFetchDestination_Script, cors);
}

// Returns a fetch of `url` for `destination` with `settings`, which the context waits for, from the window's document.
// It goes to the host's fetcher once the caller has set its callback and posts it.
HtmlFetch* createFetch(PrHtmlPage* page, PrStringView url, DomFetchDestination destination, FetchSettings settings) {
    HtmlFetch* fetch = allocZeroed<HtmlFetch>();
    fetch->page = page;
    fetch->next = page->fetches;
    if (page->fetches != nullptr)
        page->fetches->previous = fetch;
    page->fetches = fetch;
    ++page->fetchesStarted;
    if (settings.delaysLoad)
        ++page->delayingFetches;
    fetch->destination = destination;
    fetch->requested = htmlWindowClockNow(page->window);
    fetch->delaysLoad = settings.delaysLoad;
    fetch->agent = page->window->agent;
    fetch->fetcher = page->host.fetcher;
    fetch->url = prRawStringCopy(url);
    fetch->origin = htmlWindowOrigin(page->window);
    fetch->referrer = prUrlSerialize(page->window->document->url, PrUrlSerialization_Whole);
    fetch->referrerPolicy = page->window->document->referrerPolicy;
    fetch->embedderPolicy = page->window->embedderPolicy;
    fetch->secureClient = prHtmlWindowIsSecureContext(page->window);
    fetch->mode = settings.mode;
    fetch->credentials = settings.credentials;
    prMutexInit(&fetch->lock);
    return fetch;
}

// Starts the fetch on the fetcher's loop, with a reference for each side.
void postFetch(HtmlFetch* fetch) {
    fetch->references.store(2);
    prNetPost(prFetchNetworkNet(fetch->fetcher), beginOnLoop, fetch);
}

// Answers the fetch without its fetcher, with `status`, in a task as the loop's answer would be. The agent holds the
// only reference.
void answerFetch(HtmlFetch* fetch, PrStatus status) {
    fetch->status = status;
    fetch->references.store(1);
    fetch->answered = true;
    htmlWindowQueueTask(fetch->page->window, completeFetchTask, fetch, dropFetch);
}

// The media types of the formats that a server may choose between by a request's Accept header, as a CDN chooses AVIF
// or WebP over JPEG for a client that names them.
constexpr PrStringView kNegotiatedImages[] = {"image/avif", "image/webp", "image/apng"};

// Returns the Accept header of a request for an image: the negotiated formats that `images` decodes, before the value
// that fetch/#fetching gives an image's request, so that a server sends only those that the page decodes.
PrRawString imageAccept(const PrImageCodecSet* images) {
    PrTextBuffer value{};
    for (PrStringView type : kNegotiatedImages) {
        if (!prImageCodecSetSupportsType(images, type))
            continue;
        prTextBufferAppend(&value, type);
        prTextBufferAppend(&value, ",");
    }
    prTextBufferAppend(&value, "image/png,image/svg+xml,image/*;q=0.8,*/*;q=0.5");
    PrRawString accept = prRawStringCopy(prTextBufferView(&value));
    prTextBufferReset(&value);
    return accept;
}

// Fetches `url`, an absolute URL without a fragment, for `destination` with `settings`, and calls `done` with `data`
// and the result. The result of a data: URL, or a network error for a context without a fetcher, is passed during this
// call. Any other result is passed in a task once the response arrives. If the context drops the fetch first, it calls
// `drop` with `data` instead.
void startFetch(PrHtmlPage* page, PrStringView url, DomFetchDestination destination, PrFetchInitiator initiator,
        PrStringView referrerPolicy, FetchSettings settings, DomFetchFn done, void* PR_NULLABLE data,
        void (*PR_NULLABLE drop)(void* PR_NULLABLE data)) {
    if (prAsciiStartsWithFold(url, "data:") || page->host.fetcher == nullptr) {
        PrRawString* body = allocZeroed<PrRawString>();
        PrRawString contentType = {};
        PrStatus status = PrStatus_NotSupported;
        if (prAsciiStartsWithFold(url, "data:"))
            status = prUrlProcessData(url, body, &contentType);
        // The decoded body becomes a blob without a copy, which a receiver that keeps it retains.
        const PrBlob* blob = nullptr;
        if (status == PrStatus_Ok)
            blob = prBlobCreate(prStringBytes(prRawStringView(body)), freeDataBody, body);
        else
            freeDataBody(body, PrByteView{});
        // A data: URL's origin is opaque, which is the origin of no document.
        DomFetchResult result{
            .status = status,
            .responseStatus = uint16_t(status == PrStatus_Ok ? 200 : 0),
            .body = blob,
            .contentType = prRawStringView(&contentType),
            .contentLanguage = PrStringView{nullptr, 0},
            .url = status == PrStatus_Ok ? url : PrStringView{nullptr, 0},
        };
        done(data, &result);
        prBlobRelease(blob);
        prRawStringReset(&contentType);
        return;
    }
    HtmlFetch* fetch = createFetch(page, url, destination, settings);
    if (destination == DomFetchDestination_Image && page->host.images != nullptr)
        fetch->requestHeaders.push(HtmlFetchHeader{prRawStringCopy("Accept"), imageAccept(page->host.images)});
    fetch->initiator = initiator;
    // An element's valid attribute overrides its document's policy (html/#referrer-policy-attribute).
    domReferrerPolicyFromToken(referrerPolicy, &fetch->referrerPolicy);
    fetch->done = done;
    fetch->data = data;
    fetch->drop = drop;
    postFetch(fetch);
}

// The document host's fetch, which goes through its browsing context.
void fetchHost(void* PR_NULLABLE context, const DomFetchRequest* request, DomFetchFn done, void* PR_NULLABLE data,
        void (*PR_NULLABLE drop)(void* PR_NULLABLE data)) {
    PrHtmlPage* page = static_cast<PrHtmlPage*>(context);
    PrFetchInitiator initiator = PrFetchInitiator_Other;
    switch (request->initiator) {
        case DomFetchInitiator_Other:
            break;
        case DomFetchInitiator_Css:
            initiator = PrFetchInitiator_Css;
            break;
        case DomFetchInitiator_Link:
            initiator = PrFetchInitiator_Link;
            break;
        case DomFetchInitiator_Audio:
            initiator = PrFetchInitiator_Audio;
            break;
        case DomFetchInitiator_Video:
            initiator = PrFetchInitiator_Video;
            break;
    }
    startFetch(page, request->url, request->destination, initiator, request->referrerPolicy,
        fetchSettingsOf(request->destination, request->cors), done, data, drop);
}

// Frees the script, or leaves it to the fetch that refers to it, which frees it when the fetch is answered.
void releaseScript(PreparedScript* script) {
    script->released = true;
    // A script that will not run no longer blocks rendering.
    htmlUnblockRendering(script->element);
    if (script->fetching)
        return;
    domNodeUnhold(script->element);
    prRawStringReset(&script->source);
    prRawStringReset(&script->url);
    prRawStringReset(&script->baseUrl);
    prMemoryFree(script);
}

// Returns the module of the window's module map at `url` with the module type `type`, or kArrayMissing.
HtmlModuleIndex findModule(const PrHtmlPage* page, PrStringView url, PrHtmlModuleType type) {
    for (HtmlModuleIndex i = 0; i < page->modules.count; ++i) {
        const HtmlModule& module = page->modules.data[i];
        if (!prRawStringIsNull(&module.url) && prRawStringView(&module.url) == url && module.type == type)
            return i;
    }
    return kArrayMissing;
}

// Returns Failed if the fetch of a module that the graph at `root` reaches failed
// (html/#fetch-the-descendants-of-and-link-a-module-script), or else Fetching while a module of it is being fetched, or
// else Parsed.
HtmlModuleState moduleGraphState(const PrHtmlPage* page, HtmlModuleIndex root) {
    RawArray<bool> reached;
    reached.resize(page->modules.count);
    for (uint32_t i = 0; i < reached.count; ++i)
        reached.data[i] = false;
    RawArray<HtmlModuleIndex> pending;
    pending.push(root);
    reached.data[root] = true;
    HtmlModuleState state = HtmlModuleState_Parsed;
    while (pending.count != 0 && state != HtmlModuleState_Failed) {
        const HtmlModule& module = page->modules.data[pending.last()];
        pending.pop();
        if (module.state != HtmlModuleState_Parsed) {
            state = module.state;
            continue;
        }
        for (uint32_t i = 0; i < module.requestCount; ++i) {
            HtmlModuleIndex request = page->moduleRequests.data[module.firstRequest + i];
            if (!reached.data[request]) {
                reached.data[request] = true;
                pending.push(request);
            }
        }
    }
    reached.reset();
    pending.reset();
    return state;
}

void settleModulesTask(void* data);

// Queues the task that settles the waits for module graphs.
void queueModules(PrHtmlPage* page) {
    if (page->modulesQueued)
        return;
    page->modulesQueued = true;
    htmlWindowQueueTask(page->window, settleModulesTask, page,
        [](void* data) { static_cast<PrHtmlPage*>(data)->modulesQueued = false; });
}

// The fetch of a module of the module map.
struct ModuleFetch {
    PrHtmlPage* page;
    HtmlModuleIndex module;
};

void parseModule(PrHtmlPage* page, HtmlModuleIndex index, const PrHtmlScript& script);

// Receives a module's response, and parses the module if the response is ok and its MIME type matches the module type
// (html/#fetch-a-single-module-script). A module script is UTF-8. The map keys the module by the URL that it was
// requested at, and its imports resolve against the URL of its response, after redirects.
void moduleFetched(void* PR_NULLABLE data, const DomFetchResult* result) {
    ModuleFetch* fetch = static_cast<ModuleFetch*>(data);
    PrHtmlPage* page = fetch->page;
    HtmlModuleIndex index = fetch->module;
    prMemoryFree(fetch);
    PrHtmlModuleType type = page->modules.data[index].type;
    PrStringView essence = prMimeTypeEssenceFromString(result->contentType);
    bool typed = type == PrHtmlModuleType_Json ? prMimeTypeIsJson(essence) : prMimeTypeIsJavaScript(essence);
    if (!domFetchIsOk(result) || !typed) {
        page->modules.data[index].state = HtmlModuleState_Failed;
    } else {
        PrRawString decoded = {};
        PrCharsetDecoder decoder = prCharsetDecoderMake(PrCharset_Utf8, 0);
        PrStringView text = prCharsetDecodeView(&decoder, domFetchText(result), PrCharsetInput_Final, &decoded);
        PrRawString url = prRawStringClone(&page->modules.data[index].url);
        PrRawString base = result->url.data != nullptr ? prRawStringCopy(result->url) : prRawStringClone(&url);
        PrHtmlScript script{
            .source = text.data != nullptr ? text : "",
            .url = prRawStringView(&url),
            .baseUrl = prRawStringView(&base),
            .kind = PrHtmlScriptKind_Module,
            .moduleType = type,
            .external = true,
            .line = 1,
            .column = 1,
        };
        parseModule(page, index, script);
        prRawStringReset(&url);
        prRawStringReset(&base);
        prRawStringReset(&decoded);
    }
    queueModules(page);
}

void dropModuleFetch(void* PR_NULLABLE data) {
    prMemoryFree(data);
}

// Fetches the module of the map at `index` with CORS (html/#fetch-a-single-module-script). The fetch does not delay the
// load event: a module script does, while it waits to run, and an import() does not.
void fetchModule(PrHtmlPage* page, HtmlModuleIndex index) {
    const HtmlModule& module = page->modules.data[index];
    PrStringView url = prRawStringView(&module.url);
    PrRawString request = prRawStringCopy(prStringSlice(url, 0, prStringFindByte(url, '#')));
    FetchSettings mode{PrFetchMode_Cors, module.credentials, false};
    ModuleFetch* fetch = allocZeroed<ModuleFetch>();
    *fetch = ModuleFetch{page, index};
    DomFetchDestination destination =
        module.type == PrHtmlModuleType_Json ? DomFetchDestination_Json : DomFetchDestination_Script;
    startFetch(page, prRawStringView(&request), destination, PrFetchInitiator_Script,
        PrStringView{nullptr, 0}, mode, moduleFetched, fetch, dropModuleFetch);
    prRawStringReset(&request);
}

// Returns the module of the map at `url` with the module type `type`, which is added if the map lacks it. A module that
// is added appends its index to `added`, and its fetch is the caller's to start. A module whose fetch failed is not
// kept (html/#fetch-a-single-module-script), so it is fetched again, as one that is added is.
HtmlModuleIndex addModule(PrHtmlPage* page, PrStringView url, PrHtmlModuleType type, PrFetchCredentials credentials,
        RawArray<HtmlModuleIndex>* added) {
    HtmlModuleIndex index = findModule(page, url, type);
    if (index != kArrayMissing && page->modules.data[index].state == HtmlModuleState_Failed) {
        page->modules.data[index].state = HtmlModuleState_Fetching;
        page->modules.data[index].credentials = credentials;
        added->push(index);
    }
    if (index != kArrayMissing)
        return index;
    index = page->modules.count;
    page->modules.push(HtmlModule{.url = prRawStringCopy(url), .type = type, .credentials = credentials});
    added->push(index);
    return index;
}

// A module that a module imports, as the host reports it.
struct ModuleRequest {
    PrRawString url;
    PrHtmlModuleType type;
};

void collectRequest(void* PR_NULLABLE context, PrStringView url, PrHtmlModuleType type) {
    static_cast<RawArray<ModuleRequest>*>(context)->push(ModuleRequest{prRawStringCopy(url), type});
}

// Parses `script` into the module at `index` with the host, records the modules that it imports, and fetches those that
// the map lacks (html/#fetch-the-descendants-of-and-link-a-module-script). The fetches start once the module's imports
// are recorded, since the fetch of a data: URL is answered during the call that starts it.
void parseModule(PrHtmlPage* page, HtmlModuleIndex index, const PrHtmlScript& script) {
    RawArray<ModuleRequest> requests;
    uint32_t record = page->host.parseModule(page->host.context, page, &script, collectRequest, &requests);
    PrFetchCredentials credentials = page->modules.data[index].credentials;
    RawArray<HtmlModuleIndex> added;
    uint32_t first = page->moduleRequests.count;
    for (uint32_t i = 0; i < requests.count; ++i) {
        const ModuleRequest& request = requests.data[i];
        page->moduleRequests.push(addModule(page, prRawStringView(&request.url), request.type, credentials, &added));
        prRawStringReset(&requests.data[i].url);
    }
    requests.reset();
    HtmlModule& module = page->modules.data[index];
    module.state = HtmlModuleState_Parsed;
    module.record = record;
    module.firstRequest = first;
    module.requestCount = page->moduleRequests.count - first;
    for (uint32_t i = 0; i < added.count; ++i)
        fetchModule(page, added.data[i]);
    added.reset();
}

// Settles the waits whose module graphs are fetched or failed, among those that wait when it starts. A module script
// becomes ready. An import()'s callback is called, and the waits that it adds are left to the next settling.
void settleModules(PrHtmlPage* page) {
    uint32_t end = page->moduleWaits.count;
    for (uint32_t i = 0; i < end;) {
        HtmlModuleWait wait = page->moduleWaits.data[i];
        HtmlModuleState state = moduleGraphState(page, wait.root);
        if (state == HtmlModuleState_Fetching) {
            ++i;
            continue;
        }
        page->moduleWaits.erase(i);
        --end;
        if (wait.script != nullptr) {
            wait.script->ready = true;
            wait.script->moduleFailed = state == HtmlModuleState_Failed;
        } else
            wait.done(wait.context, state == HtmlModuleState_Parsed ? PrStatus_Ok : PrStatus_NotFound);
    }
}

void settleModulesTask(void* data) {
    PrHtmlPage* page = static_cast<PrHtmlPage*>(data);
    page->modulesQueued = false;
    settleModules(page);
    advance(page);
}

// Makes `script` wait for the graph at `root`. The script is ready at once if the graph is fetched.
void waitForModules(PrHtmlPage* page, PreparedScript* script, HtmlModuleIndex root) {
    script->module = root;
    HtmlModuleState state = moduleGraphState(page, root);
    script->ready = state != HtmlModuleState_Fetching;
    script->moduleFailed = state == HtmlModuleState_Failed;
    if (!script->ready)
        page->moduleWaits.push(HtmlModuleWait{.root = root, .script = script});
}

// Empties the module map, once the fetches of its modules are dropped, when the window's document is replaced or the
// context destroyed. An import() that waits is called with Lost.
void dropModules(PrHtmlPage* page) {
    RawArray<HtmlModuleWait> waits = page->moduleWaits;
    page->moduleWaits = {};
    for (uint32_t i = 0; i < waits.count; ++i) {
        if (waits.data[i].script == nullptr)
            waits.data[i].done(waits.data[i].context, PrStatus_Lost);
    }
    waits.reset();
    for (uint32_t i = 0; i < page->modules.count; ++i)
        prRawStringReset(&page->modules.data[i].url);
    page->modules.reset();
    page->moduleRequests.reset();
}

// html/#execute-the-script-element
PrStatus executeScript(PrHtmlPage* page, const PreparedScript* prepared) {
    htmlUnblockRendering(prepared->element);
    bool module = prepared->kind == PrHtmlScriptKind_Module;
    // A module script's result is its graph's as it settled (html/#fetch-the-descendants-of-and-link-a-module-script):
    // a failed module that another graph fetches again since is no module of this one's.
    bool failed = module ? prepared->moduleFailed : prRawStringIsNull(&prepared->source);
    if (failed) {
        domEventFire(prepared->element, "error", domDocumentNow(prepared->element->document));
        return PrStatus_Ok;
    }
    PrHtmlScript script{
        .source = prRawStringView(&prepared->source),
        .url = prRawStringView(&prepared->url),
        .baseUrl = prRawStringView(&prepared->baseUrl),
        .kind = prepared->kind,
        .external = prepared->external,
        .line = prepared->line,
        .column = prepared->column,
        .module = module ? page->modules.data[prepared->module].record : 0,
    };
    bool running = page->runningScript;
    page->runningScript = running || (page->parsing && prepared->kind == PrHtmlScriptKind_Classic);
    PrDomElement* previous = page->window->currentScript;
    bool shadow = domNodeShadowRoot(domNodeRoot(prepared->element)) != nullptr;
    page->window->currentScript = prepared->kind == PrHtmlScriptKind_Classic && !shadow ? prepared->element : nullptr;
    // An external or module script cannot open the document by writing to it.
    bool destructive = prepared->external || prepared->kind == PrHtmlScriptKind_Module;
    page->ignoreDestructiveWrites += destructive;
    PrStatus status = page->host.execute(page->host.context, page, &script);
    page->ignoreDestructiveWrites -= destructive;
    page->window->currentScript = previous;
    // The load event is part of the script's execution, so its listeners write at the insertion point too.
    if (status == PrStatus_Ok && prepared->external)
        domEventFire(prepared->element, "load", domDocumentNow(prepared->element->document));
    page->runningScript = running;
    return status;
}

// Receives the result of fetching a script's source. The script becomes ready to run, with its source, or without one
// for a network error.
void scriptFetched(void* PR_NULLABLE data, const DomFetchResult* result) {
    PreparedScript* script = static_cast<PreparedScript*>(data);
    script->fetching = false;
    script->ready = true;
    if (result->status == PrStatus_Ok) {
        // A classic script is decoded in the charset of its byte order mark, or of its response, or its own
        // (html/#fetch-a-classic-script). A module script is UTF-8 (html/#fetch-a-single-module-script).
        PrStringView body = domFetchText(result);
        PrCharset charset = script->charset;
        if (script->kind == PrHtmlScriptKind_Classic) {
            PrCharset response = prMimeTypeCharsetFromString(result->contentType);
            charset = prCharsetSniffBom(body);
            if (charset == PrCharset_None)
                charset = response != PrCharset_None ? response : script->charset;
        }
        PrCharsetDecoder decoder = prCharsetDecoderMake(charset, 0);
        PrStringView text = prCharsetDecodeView(&decoder, body, PrCharsetInput_Final, &script->source);
        // Text that decoded in place is still the response's, which the fetch frees.
        if (prRawStringIsNull(&script->source))
            script->source = prRawStringCopy(text.data != nullptr ? text : "");
        // A classic script's imports resolve against its response's URL, after redirects, or against about:blank if its
        // errors are muted, as a cross-origin script fetched without CORS has them (html/#creating-a-classic-script).
        if (script->kind == PrHtmlScriptKind_Classic && (result->url.data != nullptr || result->opaque))
            prRawStringReplace(&script->baseUrl, result->opaque ? PrStringView{"about:blank"} : result->url);
    }
    if (script->released)
        releaseScript(script);
}

void dropScriptFetch(void* PR_NULLABLE data) {
    PreparedScript* script = static_cast<PreparedScript*>(data);
    script->fetching = false;
    script->ready = true;
    if (script->released)
        releaseScript(script);
}

// Fetches the script that `src` names. The script is ready at once, with no source, if there is nothing to fetch.
// Otherwise it is ready once the fetch is answered.
void fetchScript(PrHtmlPage* page, PreparedScript* script, PrStringView src, const PrUrl* base) {
    PrUrl* resource = nullptr;
    if (src.size == 0 || prUrlCreate(src, base, page->window->document->charset, &resource) != PrStatus_Ok) {
        prUrlDestroy(resource);
        script->ready = true;
        return;
    }
    script->url = prUrlSerialize(resource, PrUrlSerialization_Whole);
    script->baseUrl = prRawStringClone(&script->url);
    if (script->kind == PrHtmlScriptKind_Module) {
        prUrlDestroy(resource);
        RawArray<HtmlModuleIndex> added;
        FetchSettings mode = scriptSettingsOf(script->element, script->kind);
        HtmlModuleIndex root =
            addModule(page, prRawStringView(&script->url), PrHtmlModuleType_JavaScript, mode.credentials, &added);
        if (added.count != 0)
            fetchModule(page, root);
        added.reset();
        waitForModules(page, script, root);
        return;
    }
    // html/#prepare-the-script-element: the charset that the element names, or else its document's output charset
    // (encoding/#get-an-output-encoding). A script is ASCII-compatible text, which a UTF-16 document's charset says
    // nothing about, so it falls back to UTF-8.
    PrCharset named = prCharsetFromLabel(domAttributeValue(script->element, "charset"));
    if (script->kind == PrHtmlScriptKind_Module)
        script->charset = PrCharset_Utf8;
    else if (named != PrCharset_None)
        script->charset = named;
    else
        script->charset = prCharsetOutput(page->window->document->charset);
    PrRawString request = prUrlSerialize(resource, PrUrlSerialization_ExcludeFragment);
    prUrlDestroy(resource);
    script->fetching = true;
    FetchSettings mode = scriptSettingsOf(script->element, script->kind);
    startFetch(page, prRawStringView(&request), DomFetchDestination_Script, PrFetchInitiator_Script,
        domAttributeValue(script->element, "referrerpolicy"), mode, scriptFetched, script, dropScriptFetch);
    prRawStringReset(&request);
}

// Returns the attribute that names an external script's source: an HTML script's src, or an SVG script's href, or its
// XLink href if it has no href (SVG2/#ScriptElement).
PrStringView scriptSource(const PrDomElement* element) {
    if (element->space != PrDomNamespace_Svg)
        return domAttributeValue(element, "src");
    PrStringView href = domAttributeValue(element, "href");
    if (href.data != nullptr)
        return href;
    const PrDomAttr* xlink = domAttribute(element, PrDomNamespace_XLink, "href");
    return xlink != nullptr ? prRawStringView(&xlink->value) : PrStringView{};
}

// Pauses the parse of the window's document, which its HTML or XML parser runs.
void pauseParse(PrHtmlPage* page) {
    if (page->window->document->kind == DomDocumentKind_Xml)
        prXmlParserPause(page->xml.parser);
    else
        page->parser.paused = true;
}

// Returns true if a script paused the parse of the window's document.
bool parsePaused(const PrHtmlPage* page) {
    if (page->window->document->kind == DomDocumentKind_Xml)
        return page->xml.parser != nullptr && prXmlParserIsPaused(page->xml.parser);
    return page->parser.paused;
}

// html/#prepare-the-script-element. An inline script's text starts at `line` and `column` of its document's source, or
// at 1 and 1 for a script that no parser inserted. A parser-inserted classic script that is not deferred or async
// blocks the parser until the script is fetched and no style sheet blocks scripts (html/#parsing-xhtml-documents for
// the XML parser). An external or module script that no parser inserted runs later, in a task (advance): as soon as it
// is ready if it is async, which such a script is unless it is told otherwise, and otherwise in the order of insertion.
PrStatus prepareScriptAt(PrHtmlPage* page, PrDomElement* element, uint32_t line, uint32_t column) {
    DomScriptFlags flags = domScriptFlags(element);
    if ((flags & DomScriptFlag_Started) != 0)
        return PrStatus_Ok;
    // A parser-inserted script that does not start here is left for script to start, as a script that no parser
    // inserted, which is async unless it says otherwise.
    bool parserInserted = (flags & DomScriptFlag_ParserInserted) != 0;
    bool async = domAttributeValue(element, "async").data != nullptr;
    DomScriptFlags left = flags & ~DomScriptFlag_ParserInserted;
    if (parserInserted && !async)
        left &= ~DomScriptFlag_NotForceAsync;
    domScriptSetFlags(element, left);
    PrStringView src = scriptSource(element);
    PrRawString text = src.data == nullptr ? domNodeTextContent(element) : PrRawString{};
    PrHtmlScriptKind kind = PrHtmlScriptKind_Classic;
    if (src.data == nullptr && prRawStringIsEmpty(&text)) {
        prRawStringReset(&text);
        domScriptSetFlags(element, flags);
        return PrStatus_Ok;
    }
    if (!domIsConnected(element) || !scriptKind(element, &kind)) {
        prRawStringReset(&text);
        return PrStatus_Ok;
    }
    domScriptSetFlags(element, flags | DomScriptFlag_Started);
    // A script that this context's parser made, but that script moved into another document before the parser finished
    // it, has started there and never runs, even if it moves back (html/#prepare-the-script-element, intended
    // document).
    if (element->document != page->window->document) {
        prRawStringReset(&text);
        return PrStatus_Ok;
    }
    bool forceAsync = (flags & DomScriptFlag_NotForceAsync) == 0;
    if ((kind == PrHtmlScriptKind_Classic && domAttributeValue(element, "nomodule").data != nullptr) ||
            (kind == PrHtmlScriptKind_Module && page->host.parseModule == nullptr)) {
        prRawStringReset(&text);
        return PrStatus_Ok;
    }
    domNodeHold(element);
    PreparedScript* script = allocZeroed<PreparedScript>();
    *script = PreparedScript{
        .element = element,
        .source = text,
        .kind = kind,
        .external = src.data != nullptr,
        .line = 1,
        .column = 1,
    };
    // An external script, or an inline module, whose blocking holds render blocks rendering until it runs
    // (html/#prepare-the-script-element).
    if ((script->external || kind == PrHtmlScriptKind_Module) && htmlPotentiallyRenderBlocking(element))
        htmlBlockRendering(element);
    PrUrl* base = domDocumentBaseUrl(page->window->document);
    if (script->external) {
        fetchScript(page, script, src, base);
    } else {
        script->url = prUrlSerialize(page->window->document->url, PrUrlSerialization_Whole);
        script->baseUrl = prUrlSerialize(base, PrUrlSerialization_Whole);
        script->line = line;
        script->column = column;
        script->ready = true;
        if (script->kind == PrHtmlScriptKind_Module) {
            HtmlModuleIndex root = page->modules.count;
            FetchSettings mode = scriptSettingsOf(element, script->kind);
            page->modules.push(HtmlModule{.credentials = mode.credentials});
            PrHtmlScript parsed{
                .source = prRawStringView(&script->source),
                .url = prRawStringView(&script->url),
                .baseUrl = prRawStringView(&script->baseUrl),
                .kind = PrHtmlScriptKind_Module,
                .line = line,
                .column = column,
            };
            parseModule(page, root, parsed);
            waitForModules(page, script, root);
        }
    }
    prUrlDestroy(base);
    bool defer = domAttributeValue(element, "defer").data != nullptr;
    bool blocking = parserInserted;
    if (script->external || script->kind == PrHtmlScriptKind_Module) {
        bool soon = async || forceAsync;
        if (soon && parserInserted && script->ready) {
            // A parser-inserted async script that is ready already, such as a module that imports nothing, runs at once
            // rather than when the parse next yields.
            blocking = false;
        } else if (soon || !parserInserted) {
            (soon ? page->soon : page->inOrder).push(script);
            queueAdvance(page);
            return PrStatus_Ok;
        } else if (defer || script->kind == PrHtmlScriptKind_Module) {
            page->deferred.push(script);
            return PrStatus_Ok;
        }
    }
    // A parser-blocking script runs at once if it is ready and no sheet blocks it, as does an inline script that no
    // parser inserted (html/#script-processing-inline), even while another script runs.
    if (blocking && (!script->ready || cssDocumentHasBlockingSheet(page->window->document))) {
        page->blocking = script;
        pauseParse(page);
        return PrStatus_Ok;
    }
    PrStatus status = executeScript(page, script);
    releaseScript(script);
    return status;
}

// The status of a parser's script that ran: Lost if the script's browsing context went meanwhile, as the removal of its
// iframe makes it go, whose document parses no further (html/#abort-a-parser).
PrStatus stopIfDiscarded(const PrHtmlPage* page, PrStatus status) {
    return status == PrStatus_Ok && page->discarded ? PrStatus_Lost : status;
}

// The HTML parser's scripting hook. The script text starts at the parser's script start.
PrStatus prepareScript(void* context, PrDomElement* element) {
    PrHtmlPage* page = static_cast<PrHtmlPage*>(context);
    // The parser performs a microtask checkpoint before a script that it meets if the JavaScript execution context
    // stack is empty (html/#scriptEndTag), and not when script writes the markup.
    PrDomAgent* agent = page->window->agent;
    if (!domAgentScriptRunning(agent))
        domAgentCheckpoint(agent);
    htmlInputPosition(htmlInputText(&page->parser.tokenizer), &page->locationAt, page->parser.scriptStart, &page->line,
        &page->column);
    return stopIfDiscarded(page, prepareScriptAt(page, element, page->line, page->column));
}

// The document host's preparation of a script that no parser inserted, once it is connected or changes while connected.
// A document that is not the window's, or a window that runs no scripts, runs none.
void prepareConnectedScript(void* PR_NULLABLE context, PrDomElement* element) {
    PrHtmlPage* page = static_cast<PrHtmlPage*>(context);
    if (page->host.execute != nullptr && element->document == page->window->document)
        prepareScriptAt(page, element, 1, 1);
}

// The XML parser's scripting hook.
PrStatus prepareXmlScript(void* context, PrDomElement* element, uint32_t line, uint32_t column) {
    PrHtmlPage* page = static_cast<PrHtmlPage*>(context);
    return stopIfDiscarded(page, prepareScriptAt(page, element, line, column));
}

void queueTask(void* PR_NULLABLE context, void (*run)(void* data), void* data, void (*PR_NULLABLE drop)(void* data)) {
    htmlWindowQueueTask(static_cast<PrHtmlPage*>(context)->window, run, data, drop);
}

void queueDelayingTask(void* PR_NULLABLE context, void (*run)(void* data), void* data, void (*PR_NULLABLE drop)(void* data)) {
    htmlWindowQueueTask(static_cast<PrHtmlPage*>(context)->window, run, data, drop, true);
}

bool compileHandler(void* PR_NULLABLE context, PrDomEventTarget* target, PrDomElement* element,
        PrDomEventHandler handler, PrStringView body, PrDomEventHandlerCallback* out) {
    PrHtmlPage* page = static_cast<PrHtmlPage*>(context);
    if (page->host.compile == nullptr || isMarkdownDocument(page->window->document))
        return false;
    return page->host.compile(page->host.context, page, target, element, handler, body, out);
}

PrDomHostState elementState(void* PR_NULLABLE context, const PrDomElement* element, PrDomHostState wanted) {
    PrHtmlPage* page = static_cast<PrHtmlPage*>(context);
    if (page->host.elementState == nullptr)
        return 0;
    return page->host.elementState(page->host.context, page, element, wanted);
}

// Starts the decoder of the load's bytes in `charset`, which becomes the document's.
void startDecoder(PrHtmlPage* page, PrCharset charset, HtmlConfidence confidence) {
    page->decoder = prCharsetDecoderMake(charset, 0);
    page->confidence = confidence;
    page->window->document->charset = charset;
}

// Decides the charset of an HTML load from the bytes that have arrived (html/#encoding-sniffing-algorithm), and starts
// the decoder in it. Returns false if the bytes are not `complete` and the load waits for more of them: those that
// decide whether the input starts with a byte order mark, and the first kilobyte, which the prescan reads. A meta
// element past it changes the encoding as the parser reaches it.
bool sniffCharset(PrHtmlPage* page, PrStringView bytes, bool complete) {
    if (!complete && !prCharsetIsBomDecided(bytes))
        return false;
    PrCharset charset = prCharsetSniffBom(bytes);
    if (charset == PrCharset_None)
        charset = page->transportCharset;
    if (charset != PrCharset_None) {
        startDecoder(page, charset, HtmlConfidence_Certain);
        return true;
    }
    if (!htmlPrescan(bytes, complete, &charset))
        return false;
    // A frame takes the charset of its parent's document of the same origin.
    const PrHtmlWindow* parent = page->window->parent;
    if (charset == PrCharset_None && parent != nullptr && parent->document != nullptr) {
        PrCharset inherited = parent->document->charset;
        if (inherited != PrCharset_Utf16Be && inherited != PrCharset_Utf16Le &&
                prUrlHasSameOrigin(parent->document->url, page->window->document->url))
            charset = inherited;
    }
    startDecoder(page, charset != PrCharset_None ? charset : page->defaultCharset, HtmlConfidence_Tentative);
    return true;
}

// Changes the charset of the load to `charset`, which a meta element declares, if the parse is not certain of its
// charset (html/#change-the-encoding). If the bytes that have been decoded decode to the same text in the new charset,
// the decoder changes for the bytes that follow. Otherwise the load parses its bytes again in the new charset, and
// returns true.
bool changeEncoding(void* data, PrCharset charset) {
    PrHtmlPage* page = static_cast<PrHtmlPage*>(data);
    if (page->confidence != HtmlConfidence_Tentative)
        return false;
    PrCharset current = page->decoder.charset;
    charset = htmlDeclaredCharset(charset);
    if (current == PrCharset_Utf16Be || current == PrCharset_Utf16Le || charset == current) {
        page->confidence = HtmlConfidence_Certain;
        return false;
    }
    bool whole = page->loadSource.data != nullptr;
    PrStringView streamed = prStringSlice(prTextBufferView(&page->streamInput), 0, page->streamRead);
    PrStringView decoded = whole ? page->loadSource : streamed;
    PrCharsetInput input = whole || page->streamFlushed ? PrCharsetInput_Final : PrCharsetInput_Partial;
    PrCharsetDecoder before = prCharsetDecoderMake(current, 0);
    PrCharsetDecoder after = prCharsetDecoderMake(charset, 0);
    PrRawString first = {};
    PrRawString second = {};
    bool same = prCharsetDecodeView(&before, decoded, input, &first) == prCharsetDecodeView(&after, decoded, input, &second);
    prRawStringReset(&first);
    prRawStringReset(&second);
    if (!same) {
        page->reparse = charset;
        return true;
    }
    page->decoder = after;
    page->confidence = HtmlConfidence_Certain;
    page->window->document->charset = charset;
    return false;
}

// Fires a page transition event named `type` at the window, with its document as the target
// (html/#fire-a-page-transition-event). No document is kept for a traversal to show again, so none persists.
void firePageTransition(PrHtmlWindow* window, PrStringView type) {
    PrDomEventInit init = prDomEventInitDefault();
    init.bubbles = true;
    init.cancelable = true;
    init.timeStamp = htmlWindowClockNow(window);
    PrDomEvent* event = prHtmlPageTransitionEventAsEvent(prHtmlPageTransitionEventCreate(type, &init, false));
    event->trusted = true;
    domEventDispatch(window, event, window->document);
    domEventRelease(event);
}

// Fires beforeunload at the documents of the page and of the frames nested in it, in tree order, as checking whether
// unloading is canceled does (html/#checking-if-unloading-is-canceled). Each document is unloading while its event
// runs. Unloading goes on whatever the events say: a prompt that a canceled event asks for would accept it, as a
// browser that WebDriver drives answers one.
void fireBeforeUnload(PrHtmlPage* page) {
    PrDomDocument* document = page->window->document;
    if (document == nullptr || page->discarded)
        return;
    domNodeHold(document);
    ++document->unloadCounter;
    PrDomEvent* event = prHtmlBeforeUnloadEventAsEvent(htmlBeforeUnloadEventCreate(htmlWindowClockNow(page->window)));
    domEventDispatch(page->window, event, document);
    domEventRelease(event);
    --document->unloadCounter;
    domNodeUnhold(document);
    // A frame's script may remove frames, which the page discards but keeps until a task of its own.
    RawArray<PrHtmlPage* PR_NONNULL> children;
    children.append(page->children.data, page->children.count);
    for (PrHtmlPage* child : children)
        fireBeforeUnload(child);
    children.reset();
}

// Unloads the page's document (html/#unload-a-document), which no session history entry keeps: pagehide fires if the
// document shows, the document becomes hidden, and unload fires.
void unloadDocument(PrHtmlPage* page) {
    PrHtmlWindow* window = page->window;
    PrDomDocument* document = window->document;
    ++document->unloadCounter;
    if (document->pageShowing) {
        document->pageShowing = false;
        firePageTransition(window, "pagehide");
        // html/#update-the-visibility-state
        if (prHtmlDocumentVisibilityState(document) != PrHtmlVisibility_Hidden) {
            document->unloadHidden = true;
            domEventFire(document, "visibilitychange", htmlWindowClockNow(window), {.bubbles = true});
        }
        document->unloadHidden = true;
    }
    domEventFire(window, "unload", htmlWindowClockNow(window), {}, document);
    --document->unloadCounter;
}

// Unloads the documents of the frames nested in the page, and then the page's own
// (html/#unload-a-document-and-its-descendants). The page's document is unloading while its frames' documents unload
// too, so that a frame's script can neither open it nor navigate it.
void unloadDocumentAndDescendants(PrHtmlPage* page) {
    PrDomDocument* document = page->window->document;
    if (document == nullptr || page->discarded)
        return;
    domNodeHold(document);
    ++document->unloadCounter;
    RawArray<PrHtmlPage* PR_NONNULL> children;
    children.append(page->children.data, page->children.count);
    for (PrHtmlPage* child : children)
        unloadDocumentAndDescendants(child);
    children.reset();
    if (page->window->document == document)
        unloadDocument(page);
    --document->unloadCounter;
    domNodeUnhold(document);
}

// Discards the window's document, which a script may still hold. The document loses the objects that the window gave
// it, which the document refers to without holding them, and its listeners, as its closed window loses its own: the
// window keeps the document until the window is freed, and a listener's callback could otherwise keep the window.
void discardDocument(PrHtmlPage* page) {
    PrDomDocument* document = page->window->document;
    if (document == nullptr)
        return;
    domListenersDestroy(document->listeners);
    document->listeners = nullptr;
    prCssPresentationDestroy(page->presentation);
    page->presentation = nullptr;
    svgPresentationDestroy(page->svg);
    page->svg = nullptr;
    document->media = nullptr;
    if (document->global != nullptr)
        htmlDocumentSetFormerWindow(document, document->global);
    document->global = nullptr;
    document->host = nullptr;
    document->customElements = nullptr;
}

// Gives the window a new document. The document's media queries are evaluated against the window's environment, and the
// document fetches and queues tasks through the browsing context.
void newDocument(PrHtmlPage* page) {
    PrHtmlWindow* window = page->window;
    window->document = domDocumentCreate(DomDocumentKind_Html);
    prCssEnable(window->document);
    prSvgEnable(window->document);
    htmlEnable(window->document);
    window->document->media = &window->media;
    window->document->global = window;
    window->document->host = &page->documentHost;
    window->document->clock = window->clock;
    window->document->customElements = window->customElements;
    if (page->host.font != nullptr && page->host.shaper != nullptr) {
        PrCssPresentationEmbedding embedding =
            window->parent != nullptr ? PrCssPresentationEmbedding_Frame : PrCssPresentationEmbedding_TopLevel;
        uint32_t sheetCount = 0;
        const PrCssUserAgentSheet* sheets = prHtmlUserAgentSheets(&sheetCount);
        PrCssPresentationDesc desc{
            .document = window->document,
            .font = page->host.font,
            .shaper = page->host.shaper,
            .agent = window->agent,
            .textures = page->host.textures,
            .userAgentSheets = sheets,
            .userAgentSheetCount = sheetCount,
            .embedding = embedding,
        };
        page->presentation = prCssPresentationCreate(&desc);
        page->svg = svgPresentationCreate(page->presentation);
        // The window's rendering updates fire the presentation's animation events.
        cssAnimations(page->presentation->document).recordsEvents = true;
    }
}

// Fires the queued events of embedded content that are still current. The window's load event waits for them
// (html/#delay-the-load-event).
void fireElementEvents(PrHtmlPage* page) {
    while (page->elementEvents.count != 0) {
        HtmlElementEvent event = page->elementEvents.data[0];
        page->elementEvents.erase(0);
        if (event.generation == event.element->state->generation)
            domEventFire(event.element, event.error ? "error" : "load", domDocumentNow(event.element->document));
        domNodeUnhold(event.element);
    }
}

// Releases the queued events of embedded content without firing them.
void dropElementEvents(PrHtmlPage* page) {
    for (uint32_t i = 0; i < page->elementEvents.count; ++i)
        domNodeUnhold(page->elementEvents.data[i].element);
    page->elementEvents.clear();
    for (PrDomElement* embed : page->unrenderedEmbeds)
        domNodeUnhold(embed);
    page->unrenderedEmbeds.clear();
}

void fireElementEventsTask(void* context) {
    fireElementEvents(static_cast<PrHtmlPage*>(context));
}

// Queues the load or error event for the element's current content. An feImage fires neither, since filter-effects-1
// gives it no such event.
void queueElementEvent(PrHtmlPage* page, PrDomElement* element, bool error) {
    if (element->space == PrDomNamespace_Svg && element->tag == PrDomTag_FeImage)
        return;
    domNodeHold(element);
    page->elementEvents.push(HtmlElementEvent{element, domElementState(element)->generation, error});
    htmlWindowQueueTask(page->window, fireElementEventsTask, page);
}

// A fetch for an element's embedded content (html/#the-iframe-element, html/#the-img-element,
// html/#the-object-element). It holds the element (domNodeHold), and is dropped if a later update of the content
// supersedes it.
struct EmbedFetch {
    PrHtmlPage* page;
    PrDomElement* element;
    uint32_t generation;
    PrRawString url;               // the URL that it fetches, serialized with its fragment
};

EmbedFetch* newEmbedFetch(PrHtmlPage* page, PrDomElement* element, PrRawString url) {
    EmbedFetch* fetch = allocZeroed<EmbedFetch>();
    domNodeHold(element);
    *fetch = EmbedFetch{page, element, domElementState(element)->generation, url};
    return fetch;
}

// Returns the URL of the document that `result` answers `fetch` with: the response's URL after its redirects, with the
// fragment of the URL that was fetched, which a response does not carry (fetch/#concept-response-url).
PrRawString embedResponseUrl(const EmbedFetch* fetch, const DomFetchResult* result) {
    PrStringView requested = prRawStringView(&fetch->url);
    if (result->url.data == nullptr)
        return prRawStringCopy(requested);
    PrStringView fragment = domUrlFragment(requested);
    PrTextBuffer url = {};
    prTextBufferAppend(&url, result->url);
    if (fragment.data != nullptr) {
        prTextBufferAppendChar(&url, '#');
        prTextBufferAppend(&url, fragment);
    }
    return prTextBufferTake(&url);
}

void dropEmbedFetch(void* PR_NULLABLE data) {
    EmbedFetch* fetch = static_cast<EmbedFetch*>(data);
    if (fetch->element->state != nullptr && fetch->element->state->generation == fetch->generation)
        fetch->element->state->imageFetching = false;
    domNodeUnhold(fetch->element);
    prRawStringReset(&fetch->url);
    prMemoryFree(fetch);
}

// Returns true if the content that a fetch is for is still the element's content.
bool isCurrent(const EmbedFetch* fetch) {
    return fetch->element->state != nullptr && fetch->element->state->generation == fetch->generation;
}

// Sets the child's viewport to the iframe's width and height attributes, which are dimension values, or else to an
// iframe's default size (html/#the-iframe-element). A percentage is relative to a container that the engine does not
// lay out, so it means the default size. A scrolling attribute of off, noscroll or no hides the viewport's scrollbars
// (html/#the-page).
void frameViewport(PrHtmlPage* child, const PrDomElement* element) {
    PrStringView scrolling = domAttributeValue(element, "scrolling");
    bool hidden = prAsciiEqualsFold(scrolling, "off") ||
        prAsciiEqualsFold(scrolling, "noscroll") || prAsciiEqualsFold(scrolling, "no");
    htmlPageSetViewportScrollbars(child, !hidden);
    struct ViewportSide {
        PrStringView attribute;
        double fallback;
    };
    constexpr ViewportSide kSides[] = {{"width", 300}, {"height", 150}};
    double sizes[2];
    for (uint32_t i = 0; i < 2; ++i) {
        bool percentage = false;
        if (!domParseDimension(domAttributeValue(element, kSides[i].attribute), &sizes[i], &percentage) || percentage)
            sizes[i] = kSides[i].fallback;
    }
    prHtmlPageSetViewport(child, PrVec2{float(sizes[0]), float(sizes[1])});
}

// Discards the page's browsing context and those nested in it (html/#destroy-a-child-navigable): their tasks no longer
// run and their media stops. Its parent destroys the page in a task of its own (reapDiscarded).
void discardPage(PrHtmlPage* page) {
    page->discarded = true;
    htmlHistoryForget(page->window->history, page->window->historyNavigable);
    htmlBrowsingContextDiscard(page->context);
    domAgentRemoveGlobal(page->window->agent, page);
    htmlMediaReset(page->window);
    for (uint32_t i = 0; i < page->children.count; ++i)
        discardPage(page->children.data[i]);
}

// Returns true if the page or a page nested in it is in the midst of work that its destruction would pull from under
// it: a load, a parse or a parser-blocking script.
bool pageBusy(const PrHtmlPage* page) {
    if (page->loading || page->parsing || page->runningScript)
        return true;
    for (uint32_t i = 0; i < page->children.count; ++i) {
        if (pageBusy(page->children.data[i]))
            return true;
    }
    return false;
}

// Destroys the page's discarded children, each with the pages nested in it. The windows and documents that script still
// holds outlive them, closed. A child that is busy (pageBusy) waits for the next discard.
void reapDiscarded(void* data) {
    PrHtmlPage* page = static_cast<PrHtmlPage*>(data);
    page->reapQueued = false;
    for (uint32_t i = page->children.count; i-- > 0;) {
        PrHtmlPage* child = page->children.data[i];
        if (!child->discarded || pageBusy(child))
            continue;
        page->children.erase(i);
        prHtmlPageDestroy(child);
    }
}

// A queued reap that a window's tasks dropped, as its page's destruction does, is no longer queued.
void reapDropped(void* data) {
    static_cast<PrHtmlPage*>(data)->reapQueued = false;
}

// Releases the frame that the element holds, if any, and discards the browsing context that it held, which a task then
// destroys. A frame's script may be what removed the frame, so the context outlives that task.
void dropFrame(PrHtmlPage* page, PrDomElement* element) {
    PrHtmlWindow* window = page->window;
    for (uint32_t i = 0; i < window->frames.count; ++i) {
        if (window->frames.data[i].container != element)
            continue;
        for (uint32_t k = 0; k < page->children.count; ++k) {
            PrHtmlPage* child = page->children.data[k];
            if (child->window != window->frames.data[i].window)
                continue;
            domElementState(element)->embedShowedDocument |= child->showedDocument;
            discardPage(child);
        }
        if (!page->reapQueued) {
            page->reapQueued = true;
            htmlWindowQueueTask(window, reapDiscarded, page, reapDropped);
        }
        window->frames.erase(i);
        // A load that waited for the frame's document no longer does.
        queueAdvance(page);
        // The element no longer shows any browsing context's content.
        domElementState(element)->embed = 0;
        if (domIsConnected(element))
            cssPresentationElementContentChanged(element);
        return;
    }
}

// Whether a frame's document is the initial about:blank of an iframe whose src is being fetched, or the error page of a
// fetch that failed.
enum {
    FrameDocument_Navigated,
    FrameDocument_InitialBlank,
    FrameDocument_Error,
};
typedef uint8_t FrameDocument;

// Gives the element a frame that holds a new browsing context, navigated to `source` at `url` as a response with
// `headers`. The context's documents are sandboxed by `snapshot`, the flags of the navigation that loads them, or else
// by the element's sandbox attribute as it is now and the sandbox of the window around it
// (html/#determining-the-creation-sandboxing-flags). A context sandboxed from scripts gets no script host, whatever the
// page's host gives it.
void attachFrame(PrHtmlPage* page, PrDomElement* element, PrStringView source, PrStringView url,
        const PrHtmlResponseHeaders& headers, FrameDocument kind = FrameDocument_Navigated,
        const HtmlSandboxFlags* PR_NULLABLE snapshot = nullptr) {
    PrHtmlWindow* window = page->window;
    HtmlSandboxFlags sandbox = window->sandbox;
    if (snapshot != nullptr)
        sandbox = *snapshot;
    else if (element->tag == PrDomTag_Iframe && domAttribute(element, PrDomNamespace_None, "sandbox") != nullptr)
        sandbox |= htmlSandboxParse(domAttributeValue(element, "sandbox"));
    PrHtmlHost childHost = prHtmlHostDefault(nullptr);
    childHost.navigatorCompatibilityMode = page->host.navigatorCompatibilityMode;
    if (page->host.frame != nullptr)
        page->host.frame(page->host.context, page, &childHost);
    if ((sandbox & HtmlSandboxFlag_Scripts) != 0) {
        childHost.execute = nullptr;
        childHost.parseModule = nullptr;
        childHost.compile = nullptr;
        childHost.evaluate = nullptr;
    }
    // A frame's document renders in the rendering updates of the window around it, on its agent and its clock.
    childHost.agent = window->agent;
    childHost.clock = window->clock;
    if (childHost.font == nullptr)
        childHost.font = page->host.font;
    if (childHost.shaper == nullptr)
        childHost.shaper = page->host.shaper;
    if (childHost.images == nullptr)
        childHost.images = page->host.images;
    if (childHost.textures == nullptr)
        childHost.textures = page->host.textures;
    if (childHost.media == nullptr)
        childHost.media = page->host.media;
    if (childHost.mixer == nullptr)
        childHost.mixer = page->host.mixer;
    if (childHost.compress == nullptr)
        childHost.compress = page->host.compress;
    if (childHost.fetcher == nullptr)
        childHost.fetcher = page->host.fetcher;
    if (childHost.localStorage == nullptr)
        childHost.localStorage = page->host.localStorage;
    if (childHost.renderer == nullptr)
        childHost.renderer = page->host.renderer;
    if (childHost.sessionStorage == nullptr)
        childHost.sessionStorage = page->host.sessionStorage;
    HtmlPageOptions options{.parent = window, .sandbox = sandbox};
    PrHtmlPage* child = htmlPageCreate(&childHost, &options);
    child->initialBlank = kind == FrameDocument_InitialBlank;
    child->showedDocument = domElementState(element)->embedShowedDocument;
    child->targetName = prRawStringCopy(domAttributeValue(element, "name"));
    child->defaultCharset = page->defaultCharset;
    child->intercept = page->intercept;
    child->interceptContext = page->interceptContext;
    prHtmlPageSetDisplay(child, &page->display);
    prHtmlPageSetUserPreferences(child, &page->preferences);
    prHtmlPageSetPointers(child, page->devicePointers);
    // A page whose languages the host has not set gives none, so that the host's first set is the first for each frame.
    if (!prRawStringIsNull(&page->languages))
        prHtmlPageSetLanguages(child, prRawStringView(&page->languages));
    child->visibility = page->visibility;
    page->children.push(child);
    window->frames.push(HtmlFrame{.container = element, .window = child->window});
    frameViewport(child, element);
    domElementState(element)->embed = htmlPageEmbed(child);
    domElementState(element)->embedNatural = prLayoutNaturalSizeNone();
    if (domIsConnected(element))
        cssPresentationElementContentChanged(element);
    if (kind == FrameDocument_Error)
        child->navigationFailure = PrStatus_Io;
    htmlPageLoad(child, source, url, &headers);
    child->navigationFailure = PrStatus_Ok;
}

// Returns true if the element is connected in the window's document, which is where its content loads.
bool inWindow(const PrHtmlPage* page, PrDomElement* element) {
    return domIsConnected(element) && element->document == page->window->document;
}

// Receives the result of fetching an iframe's src. The iframe's browsing context navigates to the resource, or to an
// empty document at its URL if the resource does not load. If the host gives no MIME type, the resource is HTML.
// Returns the Referrer-Policy of the response whose callback is running, or the null view.
PrStringView referrerPolicyOfFetch(const PrHtmlPage* page) {
    const HtmlFetch* fetch = page->completingFetch;
    return fetch != nullptr ? prRawStringView(&fetch->responseReferrerPolicy) : PrStringView{nullptr, 0};
}

// Returns the Cross-Origin-Embedder-Policy of the response whose callback is running, or the null view.
PrStringView embedderPolicyOfFetch(const PrHtmlPage* page) {
    const HtmlFetch* fetch = page->completingFetch;
    return fetch != nullptr ? prRawStringView(&fetch->responseEmbedderPolicy) : PrStringView{nullptr, 0};
}

// Replaces the initial about:blank of the iframe that `fetch` navigates with the document of `source` at `url`, as a
// navigation of the iframe's browsing context would, with the sandbox that the navigation began with
// (html/#determining-the-creation-sandboxing-flags).
void commitFrame(EmbedFetch* fetch, PrStringView source, PrStringView url, const PrHtmlResponseHeaders& headers,
        FrameDocument kind = FrameDocument_Navigated) {
    PrHtmlWindow* initial = htmlFrameWindow(fetch->element);
    HtmlSandboxFlags sandbox = initial != nullptr ? initial->sandbox : 0;
    dropFrame(fetch->page, fetch->element);
    attachFrame(fetch->page, fetch->element, source, url, headers, kind, initial != nullptr ? &sandbox : nullptr);
}

void frameFetched(void* PR_NULLABLE data, const DomFetchResult* result) {
    EmbedFetch* fetch = static_cast<EmbedFetch*>(data);
    if (isCurrent(fetch) && inWindow(fetch->page, fetch->element)) {
        bool loaded = result->status == PrStatus_Ok;
        PrHtmlResponseHeaders headers{};
        if (loaded) {
            PrMimeSniffResource resource{.supplied = result->contentType, .flags = result->sniffFlags};
            PrStringView type = prMimeSniffComputedType(&resource, prStringBytes(domFetchText(result)));
            headers = PrHtmlResponseHeaders{
                .contentType = type,
                .contentLanguage = result->contentLanguage,
                .referrerPolicy = referrerPolicyOfFetch(fetch->page),
                .crossOriginEmbedderPolicy = embedderPolicyOfFetch(fetch->page),
            };
        }
        // A resource of a type that is handed off leaves the iframe's document in place (html/#navigate-non-Document).
        if (!loaded || loadKindOf(headers.contentType) != HtmlLoadKind_HandOff) {
            PrRawString url = embedResponseUrl(fetch, result);
            commitFrame(fetch, loaded ? domFetchText(result) : "", prRawStringView(&url), headers,
                loaded ? FrameDocument_Navigated : FrameDocument_Error);
            prRawStringReset(&url);
        }
    }
    dropEmbedFetch(fetch);
}

// Navigates an iframe to the about:blank that its src names after its insertion. The navigation completes in a task of
// its own, as every navigation but the initial insertion's does (html/#navigate), so a load handler that sets src to
// about:blank again does not run again inside itself.
void frameBlankTask(void* data) {
    EmbedFetch* fetch = static_cast<EmbedFetch*>(data);
    if (isCurrent(fetch) && inWindow(fetch->page, fetch->element))
        commitFrame(fetch, "", prRawStringView(&fetch->url), PrHtmlResponseHeaders{});
    dropEmbedFetch(fetch);
}

// Navigates an iframe to the srcdoc document whose source the fetch holds in place of a URL. The document replaces the
// initial about:blank in its window, which is of the same origin, as the first navigation of a browsing context keeps
// its window (html/#initialise-the-document-object).
void frameSrcdocTask(void* data) {
    EmbedFetch* fetch = static_cast<EmbedFetch*>(data);
    if (isCurrent(fetch) && inWindow(fetch->page, fetch->element)) {
        PrHtmlWindow* window = htmlFrameWindow(fetch->element);
        PrHtmlPage* child = window != nullptr ? htmlDocumentPage(window->document) : nullptr;
        if (child != nullptr && child->initialBlank) {
            child->awaitingSource = false;
            PrHtmlResponseHeaders headers{};
            htmlPageLoad(child, prRawStringView(&fetch->url), "about:srcdoc", &headers);
        } else {
            commitFrame(fetch, prRawStringView(&fetch->url), "about:srcdoc", PrHtmlResponseHeaders{});
        }
    }
    dropEmbedFetch(fetch);
}

// Returns true if `url` is, ignoring fragments, the URL of the page's document or of a document around it. A nested
// document with such a URL would hold another copy of its container, without end (html/#process-the-iframe-attributes).
bool loadsItself(const PrHtmlPage* page, const PrUrl* url) {
    PrRawString wanted = prUrlSerialize(url, PrUrlSerialization_ExcludeFragment);
    bool found = false;
    for (const PrHtmlWindow* window = page->window; window != nullptr && !found; window = window->parent) {
        PrRawString at = prDomDocumentUrl(window->document);
        PrStringView view = prRawStringView(&at);
        PrStringView fragment = domUrlFragment(view);
        size_t length = fragment.data != nullptr ? view.size - fragment.size - 1 : view.size;
        found = PrStringView{view.data, length} == prRawStringView(&wanted);
        prRawStringReset(&at);
    }
    prRawStringReset(&wanted);
    return found;
}

// Returns true if `url` matches about:blank (html/#matches-about:blank), whatever its query. An iframe shows such a URL
// with no fetch.
bool isBlank(const PrUrl* url) {
    return prUrlScheme(url) == "about" && prUrlPath(url) == "blank";
}

// Returns true if `url` is about:srcdoc (html/#about:srcdoc).
bool isSrcdoc(const PrUrl* url) {
    return prUrlScheme(url) == "about" && prUrlPath(url) == "srcdoc" && prUrlQuery(url).data == nullptr;
}

// The will lazy load element steps (html/#will-lazy-load-element-steps) of an img or an iframe: its loading attribute
// is in the Lazy state, and scripting is enabled for it.
bool willLazyLoad(const PrHtmlPage* page, const PrDomElement* element) {
    return (element->tag == PrDomTag_Img || element->tag == PrDomTag_Iframe) && page->host.execute != nullptr &&
        prAsciiEqualsFold(domAttributeValue(element, "loading"), "lazy");
}

// Stops an element's wait to load lazily, if it waits, and returns its request and the request's referrer policy, which
// the caller resets.
PrRawString stopLazyLoad(PrHtmlPage* page, PrDomElement* element, PrRawString* PR_NULLABLE referrerPolicy = nullptr) {
    DomElementState* state = domElementState(element);
    PrRawString request = state->lazyRequest;
    state->lazyRequest = prRawStringNull();
    state->lazySrcdoc = false;
    if (referrerPolicy != nullptr)
        *referrerPolicy = state->lazyReferrerPolicy;
    else
        prRawStringReset(&state->lazyReferrerPolicy);
    state->lazyReferrerPolicy = prRawStringNull();
    if (!prRawStringIsNull(&request) && page->lazyLoadObserver != nullptr)
        prCssIntersectionObserverUnobserve(page->lazyLoadObserver, element);
    return request;
}

void fetchImage(PrHtmlPage* page, PrDomElement* element, PrStringView request, PrStringView referrerPolicy,
    bool delaysLoad);
void navigateFrame(PrHtmlPage* page, PrDomElement* element, PrStringView url, PrStringView referrerPolicy);

// Navigates an iframe that holds its initial about:blank to its srcdoc document, in a task of its own, as a navigation
// is (html/#navigate), so that the script that set srcdoc, or inserted the iframe, runs to its end first. The load of
// the iframe's document waits for it.
void navigateSrcdoc(PrHtmlPage* page, PrDomElement* element) {
    PrHtmlWindow* frame = htmlFrameWindow(element);
    if (PrHtmlPage* child = frame != nullptr ? htmlDocumentPage(frame->document) : nullptr)
        child->awaitingSource = true;
    EmbedFetch* document = newEmbedFetch(page, element, prRawStringCopy(domAttributeValue(element, "srcdoc")));
    htmlWindowQueueTask(page->window, frameSrcdocTask, document, dropEmbedFetch, true);
}

// The lazy load resumption steps of an element that waited (html/#lazy-load-resumption-steps): an image's fetch starts,
// and an iframe's navigation, with the referrer policy that the element had as it began to wait.
void resumeLazyLoad(PrHtmlPage* page, PrDomElement* element) {
    PrRawString referrerPolicy = prRawStringNull();
    bool srcdoc = domElementState(element)->lazySrcdoc;
    PrRawString request = stopLazyLoad(page, element, &referrerPolicy);
    if (!prRawStringIsNull(&request) && srcdoc)
        navigateSrcdoc(page, element);
    else if (!prRawStringIsNull(&request) && element->tag == PrDomTag_Iframe)
        navigateFrame(page, element, prRawStringView(&request), prRawStringView(&referrerPolicy));
    else if (!prRawStringIsNull(&request))
        fetchImage(page, element, prRawStringView(&request), prRawStringView(&referrerPolicy), false);
    prRawStringReset(&request);
    prRawStringReset(&referrerPolicy);
}

// Delivers the lazy load intersection observer's entries: each image that nears the viewport resumes its load. An entry
// that the observer queued for an element before another document adopted it (embedAdoptedAway) is not this page's.
void lazyLoadIntersected(void* PR_NULLABLE context, PrCssIntersectionObserver* observer) {
    PrHtmlPage* page = static_cast<PrHtmlPage*>(context);
    PrCssIntersectionObserverEntry entries[16];
    for (uint32_t count = 0; (count = prCssIntersectionObserverTakeRecords(observer, entries, countOf(entries))) != 0;) {
        for (uint32_t i = 0; i < count; ++i) {
            if (entries[i].isIntersecting && entries[i].target->document == page->window->document)
                resumeLazyLoad(page, entries[i].target);
            prDomNodeRelease(prDomElementAsNode(entries[i].target));
        }
    }
}

// Makes an image or an iframe wait to load `request` until it nears the viewport
// (html/#start-intersection-observing-a-lazy-loading-element).
void startLazyLoad(PrHtmlPage* page, PrDomElement* element, PrStringView request) {
    if (page->lazyLoadObserver == nullptr) {
        // The lazy load root margin and scroll margin are the user agent's (html/#lazy-load-root-margin): images load
        // as they near the viewport, or the viewport of a scroller that they are in, from well before they show.
        PrCssIntersectionObserverInit init = prCssIntersectionObserverInitDefault();
        init.rootMargin = "1250px";
        init.scrollMargin = "1250px";
        PrCssIntersectionCallback callback = {.invoke = lazyLoadIntersected, .context = page};
        prCssIntersectionObserverCreate(element->document, &init, &callback, &page->lazyLoadObserver);
    }
    DomElementState* state = domElementState(element);
    state->lazyRequest = prRawStringCopy(request);
    state->lazyReferrerPolicy = prRawStringCopy(domAttributeValue(element, "referrerpolicy"));
    prCssIntersectionObserverObserve(page->lazyLoadObserver, element);
}

// Navigates an iframe that holds its initial about:blank to `url`, an absolute URL, with the referrer policy that
// `referrerPolicy` names, which its document's load waits for.
void navigateFrame(PrHtmlPage* page, PrDomElement* element, PrStringView url, PrStringView referrerPolicy) {
    PrHtmlWindow* frame = htmlFrameWindow(element);
    if (PrHtmlPage* child = frame != nullptr ? htmlDocumentPage(frame->document) : nullptr)
        child->awaitingSource = true;
    PrUrl* resolved = nullptr;
    if (prUrlCreate(url, nullptr, PrCharset_Utf8, &resolved) != PrStatus_Ok)
        return;
    EmbedFetch* fetch = newEmbedFetch(page, element, prRawStringCopy(url));
    PrRawString request = prUrlSerialize(resolved, PrUrlSerialization_ExcludeFragment);
    bool isFrame = element->tag == PrDomTag_Frame;
    DomFetchDestination destination = isFrame ? DomFetchDestination_Frame : DomFetchDestination_Iframe;
    PrFetchInitiator initiator = isFrame ? PrFetchInitiator_Frame : PrFetchInitiator_Iframe;
    startFetch(page, prRawStringView(&request), destination, initiator, referrerPolicy,
        fetchSettingsOf(destination, DomCorsSettings_NoCors), frameFetched, fetch, dropEmbedFetch);
    prRawStringReset(&request);
    prUrlDestroy(resolved);
}

// Returns true if the iframe's src names a javascript: URL, which runs in the frame's document and does not replace it.
bool srcIsJavascript(PrHtmlPage* page, PrDomElement* element) {
    if (domAttributeValue(element, "srcdoc").data != nullptr)
        return false;
    PrStringView src = domAttributeValue(element, "src");
    PrUrl* resolved = nullptr;
    bool javascript = src.size != 0 && domDocumentParseUrl(page->window->document, src, &resolved) == PrStatus_Ok &&
        prUrlScheme(resolved) == "javascript";
    prUrlDestroy(resolved);
    return javascript;
}

// Handles a change to an iframe's frame (html/#the-iframe-element). An iframe connected in the window's document
// contains a browsing context, navigated to what its attributes name. This is its srcdoc, or the resource that its src
// names, fetched through its document's browsing context, or else about:blank. Any other iframe contains no browsing
// context. Its load event follows html/#iframe-load-event-steps. An iframe that has no browsing context yet is being
// inserted (html/#process-the-iframe-attributes, initialInsertion), and fires load at once if it shows about:blank.
void frameChanged(PrHtmlPage* page, PrDomElement* element) {
    bool initialInsertion = htmlFrameWindow(element) == nullptr;
    // An inserted iframe holds a new browsing context, which has shown nothing.
    if (initialInsertion)
        domElementState(element)->embedShowedDocument = false;
    // A frame that navigates unloads the document that it shows first, unless it runs a javascript: URL in it, and one
    // whose document is unloading does not navigate. Their events run script, which may change the frame again, so its
    // attributes are read after them.
    PrHtmlWindow* shown = htmlFrameWindow(element);
    PrHtmlPage* shownPage = shown != nullptr ? htmlDocumentPage(shown->document) : nullptr;
    if (shownPage != nullptr && shownPage->window == shown && inWindow(page, element)) {
        if (shown->document->unloadCounter != 0)
            return;
        if (!srcIsJavascript(page, element)) {
            fireBeforeUnload(shownPage);
            unloadDocumentAndDescendants(shownPage);
        }
    }
    PrStringView srcdoc = domAttributeValue(element, "srcdoc");
    PrStringView src = domAttributeValue(element, "src");
    PrUrl* resolved = nullptr;
    bool parsed = srcdoc.data == nullptr && src.size != 0 &&
        domDocumentParseUrl(page->window->document, src, &resolved) == PrStatus_Ok;
    // A javascript: URL navigates the browsing context that the iframe holds, and its document stays unless the script
    // replaces it (html/#process-the-iframe-attributes). A new iframe holds an about:blank with its container's origin.
    if (parsed && prUrlScheme(resolved) == "javascript" && inWindow(page, element)) {
        PrHtmlWindow* child = htmlFrameWindow(element);
        if (child == nullptr) {
            attachFrame(page, element, "", "about:blank", PrHtmlResponseHeaders{}, FrameDocument_InitialBlank);
            child = htmlFrameWindow(element);
        }
        PrRawString href = prUrlSerialize(resolved, PrUrlSerialization_Whole);
        htmlPageNavigate(child, page->window, prRawStringView(&href), HtmlHistoryCommit_Replace);
        prRawStringReset(&href);
        PrHtmlPage* childPage = htmlDocumentPage(child->document);
        if (initialInsertion && childPage != nullptr)
            childPage->insertionNavigation = childPage->pendingNavigation;
        prUrlDestroy(resolved);
        return;
    }
    ++domElementState(element)->generation;
    PrRawString waited = stopLazyLoad(page, element);
    prRawStringReset(&waited);
    dropFrame(page, element);
    if (!inWindow(page, element)) {
        prUrlDestroy(resolved);
        return;
    }
    if (srcdoc.data != nullptr) {
        // The srcdoc document replaces the initial about:blank, unless the iframe loads lazily, which shows the initial
        // about:blank until it nears the viewport (html/#process-the-iframe-attributes).
        attachFrame(page, element, "", "about:blank", PrHtmlResponseHeaders{}, FrameDocument_InitialBlank);
        if (willLazyLoad(page, element)) {
            startLazyLoad(page, element, "about:srcdoc");
            domElementState(element)->lazySrcdoc = true;
        } else {
            navigateSrcdoc(page, element);
        }
    } else if (initialInsertion && (!parsed || isBlank(resolved))) {
        PrRawString href = parsed ? prUrlSerialize(resolved, PrUrlSerialization_Whole) : prRawStringCopy("about:blank");
        attachFrame(page, element, "", prRawStringView(&href), PrHtmlResponseHeaders{}, FrameDocument_InitialBlank);
        prRawStringReset(&href);
        domEventFire(element, "load", domDocumentNow(element->document));
    } else if (parsed && isBlank(resolved)) {
        attachFrame(page, element, "", "about:blank", PrHtmlResponseHeaders{}, FrameDocument_InitialBlank);
        page->children.data[page->children.count - 1]->awaitingSource = true;
        EmbedFetch* blank = newEmbedFetch(page, element, prUrlSerialize(resolved, PrUrlSerialization_Whole));
        htmlWindowQueueTask(page->window, frameBlankTask, blank, dropEmbedFetch);
    } else if (parsed && !loadsItself(page, resolved)) {
        // A lazy iframe shows its initial about:blank until it nears the viewport, and its document's load waits not.
        attachFrame(page, element, "", "about:blank", PrHtmlResponseHeaders{}, FrameDocument_InitialBlank);
        PrRawString url = prUrlSerialize(resolved, PrUrlSerialization_Whole);
        if (willLazyLoad(page, element))
            startLazyLoad(page, element, prRawStringView(&url));
        else
            navigateFrame(page, element, prRawStringView(&url), domAttributeValue(element, "referrerpolicy"));
        prRawStringReset(&url);
    } else {
        attachFrame(page, element, "", "about:blank", PrHtmlResponseHeaders{});
    }
    prUrlDestroy(resolved);
}

// Decodes an image that a style or an SVG image element names (DomDocumentHost::decodeImage). An SVG image is drawn
// here, and the host decodes any other image.
bool decodeImage(void* PR_NULLABLE context, PrByteView bytes, PrStringView url, DomDecodedImage* out) {
    PrHtmlPage* page = static_cast<PrHtmlPage*>(context);
    PrStringView text = prStringFromBytes(bytes);
    *out = DomDecodedImage{};
    if (htmlImageIsSvg(text)) {
        out->variants = htmlSvgImageVariants(page, text, url, false, &out->natural);
    } else if (page->host.images != nullptr && prImageTextureSourceOpenBytes(bytes, page->host.images, nullptr,
            PrImageTextureColor_Srgb, &out->image) == PrStatus_Ok) {
        // The natural size is the size of the image as its orientation displays it. For some orientations, that swaps
        // the width and height in the image's header (css-images-3/#the-image-orientation).
        PrUVec2 extent = prTextureDescDisplayedExtent(prTextureSourceDesc(out->image));
        out->natural = prLayoutNaturalSizeNone();
        out->natural.width = prLayoutUnitFromPx(float(extent.x));
        out->natural.height = prLayoutUnitFromPx(float(extent.y));
    }
    return out->image != nullptr || out->variants.painter != nullptr;
}

bool decodesImageType(void* PR_NULLABLE context, PrStringView type) {
    return htmlDecodesImageType(type, static_cast<PrHtmlPage*>(context)->host.images);
}

// Divides the natural size of the current request by its pixel density
// (html/#density-corrected-intrinsic-width-and-height).
void correctForDensity(DomElementState* state) {
    if (state->density <= 0 || state->density == 1)
        return;
    state->naturalWidth = uint32_t(prF64Round(double(state->naturalWidth) / state->density));
    state->naturalHeight = uint32_t(prF64Round(double(state->naturalHeight) / state->density));
}

// Tells the element's presentation that its content changed.
void imageContentChanged(PrDomElement* element) {
    if (!domIsConnected(element))
        return;
    // The image of an element in the SVG namespace is drawn only by the SVG content.
    if (element->space == PrDomNamespace_Svg)
        svgContentImageChanged(element);
    else
        cssPresentationElementContentChanged(element);
}

// Returns the state of the decode of `picture` in `textures`. Starts the realization of `picture` if the cache does not
// have it. The state is Ready once the picture's own texture has arrived. If only a preview's texture has arrived, the
// state is Pending, because a decoded image draws at its full detail. The state is Ready if `picture` or `textures` is
// null.
PrTextureCacheState decodeState(PrTextureCache* PR_NULLABLE textures, const PrTextureSource* PR_NULLABLE picture) {
    if (picture == nullptr || textures == nullptr)
        return PrTextureCacheState_Ready;
    // The page waits for the decode and does not repeat the ask in each frame. The ask therefore has high priority, so
    // that the read starts at once. A trim of the cache does not cancel a read that has started.
    PrTextureCacheAsk ask = prTextureCacheAskEncoded(0);
    ask.priority = PrTextureCachePriority_High;
    const PrTexture* texture = nullptr;
    PrTextureCacheState state = prTextureCacheRealize(textures, picture, ask, &texture);
    prTextureRelease(texture);
    return state == PrTextureCacheState_Partial ? PrTextureCacheState_Pending : state;
}

// Shows `bytes` as the element's image, according to the state of its current request, and notifies the element's
// presentation. A raster image starts to realize in the window's textures, so that it is decoded before it is drawn.
// The window waits for that decode (htmlImagesShow). Returns false for a raster image that does not decode. That is an
// image whose bytes do not open within the image library's limits, or whose realization failed at once, or any raster
// image of a host that decodes none. The natural size is the decoded image's, or the SVG image's own.
bool showImage(PrHtmlPage* page, PrDomElement* element, PrStringView bytes) {
    DomElementState* state = element->state;
    prTextureSourceRelease(state->picture);
    state->picture = nullptr;
    domImageVariantsRelease(state->variants);
    state->variants = DomImageVariants{};
    bool decodes = true;
    uint32_t svgWidth = 0;
    uint32_t svgHeight = 0;
    if (state->image == PrDomImageState_CompletelyAvailable && htmlSvgImageSize(bytes, &svgWidth, &svgHeight)) {
        state->naturalWidth = svgWidth;
        state->naturalHeight = svgHeight;
        correctForDensity(state);
        bool rendering = element->space == PrDomNamespace_Svg;
        state->variants = htmlSvgImageVariants(page, bytes, prRawStringView(&state->imageUrl), rendering,
            &state->vectorNatural);
    } else if (state->image == PrDomImageState_CompletelyAvailable && page->host.images != nullptr) {
        decodes = prImageTextureSourceOpenBytes(prStringBytes(bytes), page->host.images, nullptr,
            PrImageTextureColor_Srgb, &state->picture) == PrStatus_Ok;
        if (decodes && decodeState(page->window->textures, state->picture) == PrTextureCacheState_Failed) {
            prTextureSourceRelease(state->picture);
            state->picture = nullptr;
            decodes = false;
        }
        if (state->picture != nullptr) {
            PrUVec2 extent = prTextureDescDisplayedExtent(prTextureSourceDesc(state->picture));
            state->naturalWidth = extent.x;
            state->naturalHeight = extent.y;
            correctForDensity(state);
            htmlImageWaitDecode(page->window, element, nullptr);
        }
    } else if (state->image == PrDomImageState_CompletelyAvailable) {
        // A raster image is not a supported image type for a host that decodes none (html/#img-error).
        decodes = false;
    }
    imageContentChanged(element);
    return decodes;
}

// Makes the element's current request broken (html/#img-error). A broken request shows no image and has no natural
// size.
void breakImage(PrDomElement* element) {
    DomElementState* state = element->state;
    state->image = PrDomImageState_Broken;
    state->naturalWidth = 0;
    state->naturalHeight = 0;
    prTextureSourceRelease(state->picture);
    state->picture = nullptr;
    imageContentChanged(element);
}

// An image whose decode failed after the events of its request fired. `element` and the `generation` of its request
// identify the request for the error event.
struct BrokenImage {
    PrDomElement* element;
    uint32_t generation;
};

// Fires an error event at an image whose decode failed, if its request is still current.
void fireBrokenImage(void* data) {
    BrokenImage* broken = static_cast<BrokenImage*>(data);
    if (broken->element->state->generation == broken->generation)
        domEventFire(broken->element, "error", domDocumentNow(broken->element->document));
    domNodeUnhold(broken->element);
    prMemoryFree(broken);
}

// Settles and releases the promise of a waiting decode, if the decode has one. If the event of the request waited for
// the decode, queues the request's load or error event, provided that the request is still current. The load event of
// the page then stops waiting for the decode.
void settleDecode(HtmlImageDecode& decode, bool decoded) {
    if (decode.promise.settle != nullptr) {
        decode.promise.settle(decode.promise.context, decoded ? PrStringView{} : PrStringView{"EncodingError"});
        decode.promise.release(decode.promise.context);
    }
    if (PrHtmlPage* page = decode.events) {
        const DomElementState* state = decode.element->state;
        if (state != nullptr && state->generation == decode.generation)
            queueElementEvent(page, decode.element, !decoded);
        --page->delayingFetches;
        queueAdvance(page);
    }
    prRawStringReset(&decode.url);
    domNodeUnhold(decode.element);
}

// Settles a waiting decode if its request has decoded, broken or changed. Returns true if the decode settled.
bool decodeSettles(PrHtmlWindow* window, HtmlImageDecode& decode) {
    PrDomElement* element = decode.element;
    DomElementState* state = element->state;
    // An image of a document that is not fully active does not decode (html/#dom-img-decode).
    PrHtmlWindow* view = prHtmlDocumentDefaultView(element->document);
    if (view == nullptr || !htmlWindowIsFullyActive(view)) {
        settleDecode(decode, false);
        return true;
    }
    // An update can replace an available request with a request for the same image that is also available. The promise
    // then decodes the replacement request, because the update showed nothing new (html/#updating-the-image-data, the
    // list of available images).
    if (state != nullptr && state->generation != decode.generation && decode.promise.settle != nullptr &&
            decode.available && state->image == PrDomImageState_CompletelyAvailable && !state->imageFetching &&
            prRawStringView(&state->imageUrl) == prRawStringView(&decode.url))
        decode.generation = state->generation;
    // The decode keeps waiting while the fetch of its request has not answered, or has not begun because the image
    // waits to load lazily, whose request is unavailable until it does (html/#dom-img-decode).
    if (state != nullptr && state->generation == decode.generation &&
            (state->imageFetching || !prRawStringIsNull(&state->lazyRequest)))
        return false;
    if (state == nullptr || state->generation != decode.generation || state->image == PrDomImageState_Broken) {
        settleDecode(decode, false);
        return true;
    }
    // A request that is not fetching and not available has nothing to decode.
    if (state->image != PrDomImageState_CompletelyAvailable) {
        settleDecode(decode, false);
        return true;
    }
    PrTextureCacheState realized = decodeState(window->textures, state->picture);
    if (realized == PrTextureCacheState_Pending)
        return false;
    if (realized == PrTextureCacheState_Failed) {
        // The image is broken. A request whose event waited for the decode fires error in place of load. A request
        // whose load event has fired fires error after it.
        breakImage(element);
        if (decode.events == nullptr) {
            BrokenImage* broken = alloc<BrokenImage>();
            *broken = BrokenImage{element, state->generation};
            domNodeHold(element);
            htmlWindowQueueTask(window, fireBrokenImage, broken);
        }
    }
    settleDecode(decode, realized == PrTextureCacheState_Ready);
    return true;
}

// Queues the load or error event of the element's current request (queueElementEvent). If the window waits for the
// decode of the request, the request's load event waits for the decode too, and so does the page's load event. An image
// that loads with its page has therefore decoded when the page's load event fires, and it draws in the frames after
// that event.
void queueImageEvent(PrHtmlPage* page, PrDomElement* element, bool error) {
    const DomElementState* state = element->state;
    bool pending = !error && decodeState(page->window->textures, state->picture) == PrTextureCacheState_Pending;
    if (pending) {
        for (HtmlImageDecode& decode : page->window->imageDecodes) {
            if (decode.element == element && decode.generation == state->generation && decode.events == nullptr &&
                    decode.promise.settle == nullptr) {
                decode.events = page;
                ++page->delayingFetches;
                return;
            }
        }
    }
    queueElementEvent(page, element, error);
}

// Receives the result of fetching an image's source: sets its natural size and image if it decodes, and queues its load
// or error event. Returns the image that the context's document fetched at `url`, without its fragment, or null if it
// fetched none.
const HtmlAvailableImage* PR_NULLABLE availableImage(const PrHtmlPage* page, PrStringView url, DomCorsSettings cors) {
    for (uint32_t i = 0; i < page->availableImages.count; ++i) {
        const HtmlAvailableImage& image = page->availableImages.data[i];
        if (prRawStringView(&image.url) == url && image.cors == cors)
            return &image;
    }
    return nullptr;
}

void dropImageRequests(PrHtmlPage* page);

void dropAvailableImages(PrHtmlPage* page) {
    for (uint32_t i = 0; i < page->availableImages.count; ++i) {
        prRawStringReset(&page->availableImages.data[i].url);
        prBlobRelease(page->availableImages.data[i].bytes);
    }
    page->availableImages.reset();
    dropImageRequests(page);
    // The images that waited to load lazily wait for nothing of a document that has gone.
    if (page->lazyLoadObserver != nullptr) {
        prCssIntersectionObserverDisconnect(page->lazyLoadObserver);
        prCssIntersectionObserverRelease(page->lazyLoadObserver);
        page->lazyLoadObserver = nullptr;
    }
}

void imageFetched(void* PR_NULLABLE data, const DomFetchResult* result) {
    EmbedFetch* fetch = static_cast<EmbedFetch*>(data);
    if (isCurrent(fetch)) {
        DomElementState* state = fetch->element->state;
        state->imageFetching = false;
        bool loaded = result->status == PrStatus_Ok;
        PrStringView url = prRawStringView(&fetch->url);
        PrStringView request = prStringSlice(url, 0, prStringFindByte(url, '#'));
        DomCorsSettings cors = corsOf(fetch->element);
        if (loaded && availableImage(fetch->page, request, cors) == nullptr) {
            prBlobRetain(result->body);
            HtmlAvailableImage available = {
                .url = prRawStringCopy(request),
                .cors = cors,
                .crossOrigin = result->opaque,
                .bytes = result->body,
            };
            fetch->page->availableImages.push(available);
        }
        if (loaded) {
            state->image = PrDomImageState_CompletelyAvailable;
            state->imageCrossOrigin = result->opaque;
        }
        // An image that does not load, or does not decode, is broken (html/#img-error), whether or not its dimensions
        // were read, because no part of it can show.
        if (!showImage(fetch->page, fetch->element, loaded ? domFetchText(result) : PrStringView{}) || !loaded) {
            loaded = false;
            breakImage(fetch->element);
        }
        queueImageEvent(fetch->page, fetch->element, !loaded);
    }
    PrHtmlWindow* window = fetch->page->window;
    dropEmbedFetch(fetch);
    // The decodes that waited for the fetch's answer can settle after it.
    htmlImagesQueue(window);
}

// Starts the fetch of an image's current request, `request`, with the referrer policy that `referrerPolicy` names,
// which the image's load event waits for, and its document's too if `delaysLoad`: a lazily loaded image delays no load
// (html/#delay-the-load-event).
void fetchImage(PrHtmlPage* page, PrDomElement* element, PrStringView request, PrStringView referrerPolicy,
        bool delaysLoad) {
    DomElementState* state = domElementState(element);
    EmbedFetch* fetch = newEmbedFetch(page, element, prRawStringCopy(prRawStringView(&state->imageUrl)));
    state->imageFetching = true;
    FetchSettings settings = fetchSettingsOf(DomFetchDestination_Image, corsOf(element));
    settings.delaysLoad = settings.delaysLoad && delaysLoad;
    startFetch(page, request, DomFetchDestination_Image,
        element->tag == PrDomTag_Input ? PrFetchInitiator_Input : PrFetchInitiator_Img, referrerPolicy, settings,
        imageFetched, fetch, dropEmbedFetch);
}

// Fetches an image's current request, or makes it wait to load lazily: the rest of html/#update-the-image-data after
// its microtask (HtmlImageRequest).
void requestImageNow(PrHtmlPage* page, PrDomElement* element, PrStringView request) {
    // The request, of the URL that the document's base gave as the update began, waits for the image to near the
    // viewport, and its document's load waits not.
    if (willLazyLoad(page, element))
        startLazyLoad(page, element, request);
    else
        fetchImage(page, element, request, domAttributeValue(element, "referrerpolicy"), true);
}

void imageRequestRun(void* data) {
    HtmlImageRequest* queued = static_cast<HtmlImageRequest*>(data);
    PrDomElement* element = queued->element;
    if (PrHtmlPage* page = queued->page) {
        // The last request takes its place.
        HtmlImageRequest* last = page->imageRequests.data[--page->imageRequests.count];
        page->imageRequests.data[queued->at] = last;
        last->at = queued->at;
        if (element->state != nullptr && element->state->generation == queued->generation)
            requestImageNow(page, element, prRawStringView(&queued->request));
        // The fetch, if the request started one, delays the load in its place.
        --page->delayingFetches;
        queueAdvance(page);
    }
    prRawStringReset(&queued->request);
    domNodeUnhold(element);
    prMemoryFree(queued);
}

// An image's request whose microtask never runs, as the engine goes first: it fetches nothing, and delays nothing.
void imageRequestDropped(void* data) {
    HtmlImageRequest* queued = static_cast<HtmlImageRequest*>(data);
    if (PrHtmlPage* page = queued->page) {
        HtmlImageRequest* last = page->imageRequests.data[--page->imageRequests.count];
        page->imageRequests.data[queued->at] = last;
        last->at = queued->at;
        --page->delayingFetches;
        queueAdvance(page);
    }
    prRawStringReset(&queued->request);
    domNodeUnhold(queued->element);
    prMemoryFree(queued);
}

// Queues an image's request for its microtask, and delays its document's load event until then
// (html/#update-the-image-data), as the fetch that may follow delays it.
void requestImage(PrHtmlPage* page, PrDomElement* element, PrStringView request) {
    HtmlImageRequest* queued = allocZeroed<HtmlImageRequest>();
    domNodeHold(element);
    *queued = {
        .page = page,
        .element = element,
        .generation = domElementState(element)->generation,
        .at = page->imageRequests.count,
        .request = prRawStringCopy(request),
    };
    page->imageRequests.push(queued);
    ++page->delayingFetches;
    domAgentQueueMicrotask(page->window->agent, imageRequestRun, imageRequestDropped, queued);
}

// Lets the image requests that wait for their microtasks go with the page's document: they fetch nothing, and delay
// nothing.
void dropImageRequests(PrHtmlPage* page) {
    for (HtmlImageRequest* queued : page->imageRequests) {
        queued->page = nullptr;
        --page->delayingFetches;
    }
    page->imageRequests.reset();
}

// html/#update-the-image-data for an img or an image button whose source is `source`, which is its src attribute, or
// the null view if it has none. An image that the document has already fetched is shown at once. Any other image is
// fetched at once. Its load or error event waits for a task. Starts the request of the image `source` with the pixel
// density `density`, which replaces the current request (html/#update-the-image-data).
void updateImage(PrHtmlPage* page, PrDomElement* element, PrStringView source, double density = 1) {
    DomElementState* state = domElementState(element);
    ++state->generation;
    state->imageFetching = false;
    PrRawString waited = stopLazyLoad(page, element);
    prRawStringReset(&waited);
    state->density = density;
    prRawStringReset(&state->imageUrl);
    state->image = PrDomImageState_Broken;
    state->imageCrossOrigin = false;
    state->naturalWidth = 0;
    state->naturalHeight = 0;
    showImage(page, element, PrStringView{});
    if (source.size == 0) {
        if (source.data != nullptr)
            queueElementEvent(page, element, true);
        htmlImagesQueue(page->window);
        return;
    }
    PrUrl* url = nullptr;
    if (domDocumentParseUrl(element->document, source, &url) == PrStatus_Ok) {
        // The request is unavailable until its image arrives, or while it waits to load lazily, so the image is not
        // complete (html/#dom-img-complete).
        state->image = PrDomImageState_Unavailable;
        state->imageUrl = prUrlSerialize(url, PrUrlSerialization_Whole);
        PrRawString request = prUrlSerialize(url, PrUrlSerialization_ExcludeFragment);
        if (const HtmlAvailableImage* available = availableImage(page, prRawStringView(&request), corsOf(element))) {
            PrStringView bytes = prStringFromBytes(prBlobBytes(available->bytes));
            state->image = PrDomImageState_CompletelyAvailable;
            state->imageCrossOrigin = available->crossOrigin;
            bool decodes = showImage(page, element, bytes);
            if (!decodes)
                breakImage(element);
            queueImageEvent(page, element, !decodes);
        } else {
            requestImage(page, element, prRawStringView(&request));
        }
        prRawStringReset(&request);
    } else {
        queueElementEvent(page, element, true);
    }
    prUrlDestroy(url);
    // Queues a task that settles the decodes of the request that this request replaced.
    htmlImagesQueue(page->window);
}

// Updates an img element's image to the source that it selects for the window's display (html_image_source.h).
void updateImageSource(PrHtmlPage* page, PrDomElement* element) {
    const CssMediaEnvironment* media = &page->window->media;
    HtmlImageEnvironment environment{
        .media = media,
        .pixelRatio = double(cssMediaEnvironmentPixelRatio(media)),
        .viewportWidth = media->features[PrCssDescriptor_MediaWidth - kCssDescriptorMediaFirst].number,
        .fontSize = media->fontSize,
        .images = page->host.images,
    };
    HtmlImageSource source = htmlSelectImageSource(element, environment);
    updateImage(page, element, source.url, source.density);
}

// Updates the image of each img element from `next` on among the children of `parent`, if `parent` is a picture: the
// img elements whose source sets a change to a source element before them can change. An img that its browsing context
// has not updated yet selects its source when it is first connected.
void sourceChanged(PrHtmlPage* page, PrDomNode* parent, PrDomNode* PR_NULLABLE next) {
    PrDomElement* picture = domElementFromNode(parent);
    if (picture == nullptr || !domIsHtml(picture, PrDomTag_Picture))
        return;
    for (PrDomNode* at = next; at != nullptr; at = at->next) {
        PrDomElement* img = domElementFromNode(at);
        if (img != nullptr && domIsHtml(img, PrDomTag_Img) && img->state != nullptr && img->state->generation != 0)
            updateImageSource(page, img);
    }
}

// Loads the image that an SVG image or feImage element shows (SVG2/embedded.html#ImageElement). An element loads
// whether or not it is connected, as an img element does (html/#update-the-image-data). It loads once for each URL that
// it names in turn, so that moving it loads nothing again.
void updateSvgImage(PrHtmlPage* page, PrDomElement* element) {
    PrStringView source = svgImageSource(element);
    PrUrl* url = nullptr;
    if (source.size != 0 && domDocumentParseUrl(element->document, source, &url) == PrStatus_Ok) {
        PrRawString whole = prUrlSerialize(url, PrUrlSerialization_Whole);
        bool same = element->state != nullptr && prRawStringView(&element->state->imageUrl) == prRawStringView(&whole);
        prRawStringReset(&whole);
        prUrlDestroy(url);
        if (same)
            return;
    }
    updateImage(page, element, source);
}

// Gives the object or embed element that `fetch` is for a content navigable, navigated to the response that `result`
// holds as a resource of the MIME type `type` (html/#navigate).
void navigateEmbedded(EmbedFetch* fetch, const DomFetchResult* result, PrStringView type) {
    PrRawString url = embedResponseUrl(fetch, result);
    attachFrame(fetch->page, fetch->element, domFetchText(result), prRawStringView(&url), PrHtmlResponseHeaders{
        .contentType = type,
        .contentLanguage = result->contentLanguage,
        .referrerPolicy = referrerPolicyOfFetch(fetch->page),
        .crossOriginEmbedderPolicy = embedderPolicyOfFetch(fetch->page),
    });
    prRawStringReset(&url);
}

// Returns the type of the resource that an object or embed fetched, as html/#the-object-element determines it, or the
// null view for an unknown type. The Content-Type of the response is its type, unless it is application/octet-stream,
// which an image type of the type attribute overrides. A response without one takes the type attribute, or else its
// computed type (mimesniff/#computed-mime-type), unless that is application/octet-stream. The engine's one plugin, the
// PDF viewer, claims no pattern of URLs.
PrStringView embeddedResourceType(const PrDomElement* element, const DomFetchResult* result) {
    constexpr PrStringView kUnknown{nullptr, 0};
    const PrDomAttr* attribute = domAttribute(element, PrDomNamespace_None, "type");
    PrStringView declared = attribute != nullptr ? prRawStringView(&attribute->value) : kUnknown;
    auto binary = [](PrStringView type) {
        return prAsciiEqualsFold(prMimeTypeEssenceFromString(type), "application/octet-stream");
    };
    if (result->contentType.size != 0) {
        if (!binary(result->contentType))
            return result->contentType;
        if (attribute == nullptr || binary(declared))
            return kUnknown;
        PrStringView essence = prMimeTypeEssenceFromString(declared);
        return prAsciiStartsWithFold(essence, "image/") && !prMimeTypeIsXml(essence) ? declared : kUnknown;
    }
    PrStringView tentative = declared;
    if (attribute == nullptr) {
        PrMimeSniffResource resource{.supplied = result->contentType, .flags = result->sniffFlags};
        tentative = prMimeSniffComputedType(&resource, prStringBytes(domFetchText(result)));
    }
    return binary(tentative) ? kUnknown : tentative;
}

// Returns true if an object or embed shows a resource of the type `type` as an image: an image type that is not an XML
// MIME type, as an SVG image's is.
bool embeddedImageType(PrStringView type) {
    PrStringView essence = prMimeTypeEssenceFromString(type);
    return prAsciiStartsWithFold(essence, "image/") && !prMimeTypeIsXml(essence);
}

// Returns true if an object or embed shows a resource of the type `type`: as an image, or as a document of a type that
// a navigable displays (loadKindOf).
bool embeddedTypeShown(PrStringView type) {
    PrStringView essence = prMimeTypeEssenceFromString(type);
    return essence.size != 0 && (embeddedImageType(essence) || loadKindOf(essence) != HtmlLoadKind_HandOff);
}

// Returns true if the window's document shows no PDF in an object or embed element, or in a navigable, as a sandboxed
// document does (HtmlSandboxFlag_Plugins).
bool pdfSandboxed(const PrHtmlWindow* window) {
    return (window->sandbox & HtmlSandboxFlag_Plugins) != 0;
}

// Unloads what an object or embed element shows: its image, and its content navigable.
void clearEmbedded(PrHtmlPage* page, PrDomElement* element) {
    DomElementState* state = domElementState(element);
    state->imageFetching = false;
    state->image = PrDomImageState_Broken;
    state->naturalWidth = 0;
    state->naturalHeight = 0;
    showImage(page, element, PrStringView{});
    dropFrame(page, element);
}

// Shows the resource that an object or embed fetched, as its resource type (embeddedResourceType) says, and returns
// false if it shows nothing. An image type that is not an XML MIME type is shown as an image, which fires load, or
// error if it does not decode. Any other type that a navigable displays, such as HTML, text, an XML MIME type, which
// includes an SVG image's, or a PDF, is shown as a document in the element's content navigable, which navigates to the
// response, and whose load fires load at the element. Any other type, or an unknown one, shows nothing, as a PDF does
// in a sandboxed document.
bool showEmbedded(EmbedFetch* fetch, const DomFetchResult* result) {
    PrDomElement* element = fetch->element;
    DomElementState* state = element->state;
    PrStringView resourceType = embeddedResourceType(element, result);
    if (!embeddedTypeShown(resourceType))
        return false;
    if (embeddedImageType(resourceType)) {
        bool decoded = true;
        state->image = PrDomImageState_CompletelyAvailable;
        if (!showImage(fetch->page, element, domFetchText(result))) {
            decoded = false;
            breakImage(element);
        }
        queueImageEvent(fetch->page, element, !decoded);
        return true;
    }
    // The navigation computes the response's type from its own Content-Type and bytes.
    PrMimeSniffResource resource{.supplied = result->contentType, .flags = result->sniffFlags};
    PrStringView type = prMimeSniffComputedType(&resource, prStringBytes(domFetchText(result)));
    if (htmlIsPdfMimeType(type) && pdfSandboxed(fetch->page->window))
        return false;
    navigateEmbedded(fetch, result, type);
    return true;
}

void embedElementChanged(PrHtmlPage* page, PrDomElement* element);

// Updates the embed elements inside an object whose content changed, which are potentially active only while it shows
// its fallback content (embedActive).
void objectFallbackChanged(PrHtmlPage* page, PrDomElement* object) {
    PrDomNode* root = prDomElementAsNode(object);
    for (PrDomNode* node = domNodeNext(root, root); node != nullptr; node = domNodeNext(root, node)) {
        PrDomElement* element = domElementFromNode(node);
        if (element != nullptr && domIsHtml(element, PrDomTag_Embed))
            embedElementChanged(page, element);
    }
}

// Receives the result of fetching an object's data, which shows as showEmbedded decides, or else shows the element's
// fallback content. A resource that fails to fetch, or whose status is not ok, fires error.
void objectFetched(void* PR_NULLABLE data, const DomFetchResult* result) {
    EmbedFetch* fetch = static_cast<EmbedFetch*>(data);
    PrDomElement* element = fetch->element;
    if (isCurrent(fetch) && inWindow(fetch->page, element)) {
        element->state->imageFetching = false;
        bool shown = false;
        if (!domFetchIsOk(result))
            queueElementEvent(fetch->page, element, true);
        else
            shown = showEmbedded(fetch, result);
        if (!shown)
            objectFallbackChanged(fetch->page, element);
    }
    dropEmbedFetch(fetch);
}

// Handles a change to an object element's content (html/#the-object-element) by fetching the resource that its data
// attribute names. The object shows no fallback content while the fetch is under way (imageFetching).
void objectChanged(PrHtmlPage* page, PrDomElement* element) {
    ++domElementState(element)->generation;
    clearEmbedded(page, element);
    PrStringView data = domAttributeValue(element, "data");
    if (!inWindow(page, element) || data.size == 0) {
        objectFallbackChanged(page, element);
        return;
    }
    PrUrl* url = nullptr;
    if (domDocumentParseUrl(element->document, data, &url) == PrStatus_Ok && !loadsItself(page, url)) {
        element->state->imageFetching = true;
        objectFallbackChanged(page, element);
        EmbedFetch* fetch = newEmbedFetch(page, element, prUrlSerialize(url, PrUrlSerialization_Whole));
        PrRawString request = prUrlSerialize(url, PrUrlSerialization_ExcludeFragment);
        startFetch(page, prRawStringView(&request), DomFetchDestination_Object, PrFetchInitiator_Object,
            domAttributeValue(element, "referrerpolicy"),
            fetchSettingsOf(DomFetchDestination_Object, DomCorsSettings_NoCors), objectFetched, fetch, dropEmbedFetch);
        prRawStringReset(&request);
    } else {
        queueElementEvent(page, element, true);
    }
    prUrlDestroy(url);
}

// Returns true if an embed element is potentially active (html/#concept-embed-active), but for being rendered, which
// its setup steps check: it is connected in the window's document, has a src or a type attribute, a src that is not
// empty, and no ancestor that is a media element or an object that is not showing its fallback content, as an object
// whose fetch is under way does not yet.
bool embedActive(const PrHtmlPage* page, PrDomElement* element) {
    const PrDomAttr* src = domAttribute(element, PrDomNamespace_None, "src");
    if (!inWindow(page, element) || (src == nullptr && !domHasAttribute(element, "type")))
        return false;
    if (src != nullptr && prRawStringView(&src->value).size == 0)
        return false;
    for (PrDomElement* ancestor = domElementFromNode(element->parent); ancestor != nullptr;
            ancestor = domElementFromNode(ancestor->parent)) {
        if (domIsHtml(ancestor, PrDomTag_Audio) || domIsHtml(ancestor, PrDomTag_Video))
            return false;
        const DomElementState* state = ancestor->state;
        bool content = state != nullptr && (state->embed != 0 || state->image == PrDomImageState_CompletelyAvailable ||
            state->imageFetching);
        if (domIsHtml(ancestor, PrDomTag_Object) && content)
            return false;
    }
    return true;
}

// Receives the response to an embed's src. A network error fires load. Other content shows as an object's does
// (showEmbedded), or else displays no plugin (html/#display-no-plugin) and fires nothing. A response that is not ok
// still shows, as it would to a plugin, which may use what an error response holds.
void embedFetched(void* PR_NULLABLE data, const DomFetchResult* result) {
    EmbedFetch* fetch = static_cast<EmbedFetch*>(data);
    PrDomElement* element = fetch->element;
    if (isCurrent(fetch) && inWindow(fetch->page, element)) {
        if (result->status != PrStatus_Ok) {
            queueElementEvent(fetch->page, element, false);
        } else {
            clearEmbedded(fetch->page, element);
            showEmbedded(fetch, result);
        }
    }
    dropEmbedFetch(fetch);
}

// An embed element's setup steps waiting in a task (html/#the-embed-element-setup-steps), for the element's content
// that `generation` counts.
struct EmbedSetup {
    PrHtmlPage* page;
    PrDomElement* element;
    uint32_t generation;
};

void dropEmbedSetup(void* data) {
    EmbedSetup* setup = static_cast<EmbedSetup*>(data);
    domNodeUnhold(setup->element);
    prMemoryFree(setup);
}

// Runs an embed element's setup steps, unless another task has since been queued to run them. An embed with a src
// fetches it, as a navigation request whose response delays the document's load event, and shows what it fetched as an
// object shows it (embedFetched). html/#the-embed-element-setup-steps show only content that a plugin supports, which
// for the engine is a PDF, and display no plugin for HTML, text and images. The engine shows them, and fires load for
// them, since content relies on an embed of an HTML page, and whatwg/html#513 means to make embed process content as
// object does. So an embed displays no plugin, and fetches nothing, if its type attribute names a type that it would
// not show, or if it has only a type. It does too if its src is not of a fetch scheme, such as a javascript: URL, which
// names nothing that an embed shows: it is neither fetched nor run, and fires no load, as the network error of a fetch
// would.
void embedSetupTask(void* data) {
    EmbedSetup* setup = static_cast<EmbedSetup*>(data);
    PrHtmlPage* page = setup->page;
    PrDomElement* element = setup->element;
    if (element->state->generation == setup->generation && embedActive(page, element) && !cssViewIsRendered(element)) {
        // An embed that is not being rendered is not potentially active, and waits to be (htmlPageRenderEmbeds).
        if (!page->unrenderedEmbeds.contains(element)) {
            domNodeHold(element);
            page->unrenderedEmbeds.push(element);
        }
    } else if (element->state->generation == setup->generation && embedActive(page, element)) {
        PrUrl* url = nullptr;
        const PrDomAttr* type = domAttribute(element, PrDomNamespace_None, "type");
        bool parsed = domHasAttribute(element, "src") &&
            domDocumentParseUrl(element->document, domAttributeValue(element, "src"), &url) == PrStatus_Ok;
        if (!parsed || !prFetchSchemeIsFetch(prUrlScheme(url)) ||
                (type != nullptr && !embeddedTypeShown(prRawStringView(&type->value)))) {
            clearEmbedded(page, element);
        } else if (!loadsItself(page, url)) {
            EmbedFetch* fetch = newEmbedFetch(page, element, prUrlSerialize(url, PrUrlSerialization_Whole));
            PrRawString request = prUrlSerialize(url, PrUrlSerialization_ExcludeFragment);
            startFetch(page, prRawStringView(&request), DomFetchDestination_Embed, PrFetchInitiator_Embed,
                domAttributeValue(element, "referrerpolicy"),
                fetchSettingsOf(DomFetchDestination_Embed, DomCorsSettings_NoCors), embedFetched, fetch,
                dropEmbedFetch);
            prRawStringReset(&request);
        }
        prUrlDestroy(url);
    }
    dropEmbedSetup(setup);
}

// Handles a change to an embed element (html/#the-embed-element). An embed that is potentially active queues its setup
// steps when it becomes so, and when its src or type changes. One that is not shows nothing, and unloads its content.
void embedElementChanged(PrHtmlPage* page, PrDomElement* element) {
    DomElementState* state = domElementState(element);
    ++state->generation;
    if (!embedActive(page, element)) {
        clearEmbedded(page, element);
        return;
    }
    EmbedSetup* setup = allocZeroed<EmbedSetup>();
    domNodeHold(element);
    *setup = EmbedSetup{page, element, state->generation};
    htmlWindowQueueTask(page->window, embedSetupTask, setup, dropEmbedSetup, true);
}

// Returns true if the element has activation behavior that follows its hyperlink: an a or area element
// (html/#the-a-element, html/#the-area-element), or an SVG or MathML a element that is a hyperlink
// (SVG2/linking.html#AElement, mathml-core/#the-a-element).
bool activates(void* PR_NULLABLE, const PrDomElement* element) {
    if (element->space == PrDomNamespace_Svg || element->space == PrDomNamespace_MathMl)
        return element->tag == PrDomTag_A && domElementLink(element);
    if (htmlSummaryActivates(element) || htmlInputActivates(element) || htmlButtonActivates(element))
        return true;
    // Only a hyperlink, which has an href, activates (html/#hyperlink). A click in an editing host places the caret, so
    // a link there does not navigate.
    if ((!domIsHtml(element, PrDomTag_A) && !domIsHtml(element, PrDomTag_Area)) || !domHasAttribute(element, "href"))
        return false;
    PrDomNode* node = const_cast<PrDomElement*>(element);
    return !prHtmlElementIsContentEditable(prHtmlElementQuery(prDomNodeAsEventTarget(node)));
}

// Gives the browsing context of an iframe the iframe's new name (html/#the-iframe-element).
void frameNameChanged(const PrDomElement* element) {
    PrHtmlWindow* window = htmlFrameWindow(element);
    PrHtmlPage* child = window != nullptr ? htmlDocumentPage(window->document) : nullptr;
    if (child != nullptr)
        prRawStringReplace(&child->targetName, domAttributeValue(element, "name"));
}

void activate(void* PR_NULLABLE context, PrDomElement* element, PrDomEvent* event) {
    if (htmlSummaryActivates(element))
        htmlSummaryActivate(element, event);
    else if (htmlInputActivates(element))
        htmlInputActivate(element);
    else if (htmlButtonActivates(element))
        htmlButtonActivate(element);
    else
        htmlWindowFollowHyperlink(static_cast<PrHtmlPage*>(context)->window, element);
}

// Handles a change to embedded content that the browsing context of its document loads. An image updates when its
// source changes, and once when it is first connected, if the parser created it. An SVG image or feImage updates when
// its href or crossorigin attribute changes, and when it is connected.
void embedChanged(void* PR_NULLABLE context, PrDomElement* element, PrStringView attribute) {
    PrHtmlPage* page = static_cast<PrHtmlPage*>(context);
    bool connection = attribute.data == nullptr;
    if (element->space == PrDomNamespace_Svg) {
        // A change of the CORS settings changes the request, as it does an img's (html/#relevant-mutations).
        if (connection || attribute == "href")
            updateSvgImage(page, element);
        else if (attribute == "crossorigin")
            updateImage(page, element, svgImageSource(element));
        return;
    }
    bool fresh = element->state == nullptr || element->state->generation == 0;
    // An mglyph shows the image that its src names (mathml4/#presm_mglyph).
    if (element->space == PrDomNamespace_MathMl) {
        if (connection ? fresh : attribute == "src")
            updateImage(page, element, domAttributeValue(element, "src"));
        return;
    }
    switch (element->tag) {
        case PrDomTag_Iframe:
            if (connection || attribute == "src" || attribute == "srcdoc")
                frameChanged(page, element);
            else if (attribute == "name")
                frameNameChanged(element);
            // An iframe that leaves the Lazy state loads now (html/#attr-iframe-loading).
            else if (attribute == "loading" && !willLazyLoad(page, element))
                resumeLazyLoad(page, element);
            return;
        case PrDomTag_Object:
            if (connection || attribute == "data" || attribute == "type")
                objectChanged(page, element);
            return;
        case PrDomTag_Embed:
            if (connection || attribute == "src" || attribute == "type")
                embedElementChanged(page, element);
            return;
        case PrDomTag_Audio:
        case PrDomTag_Video:
            htmlMediaChanged(element, attribute);
            return;
        case PrDomTag_Canvas:
            htmlCanvasChanged(element, attribute);
            return;
        case PrDomTag_Img: {
            // A change of the CORS settings changes the request, and so does an insertion into a picture, whose sources
            // the img selects from (html/#reacting-to-dom-mutations).
            PrDomElement* parent = domElementFromNode(element->parent);
            bool pictured = parent != nullptr && domIsHtml(parent, PrDomTag_Picture);
            bool requested = attribute == "src" || attribute == "srcset" || attribute == "sizes" || attribute == "crossorigin";
            if (connection ? fresh || pictured : requested)
                updateImageSource(page, element);
            // An image that leaves the Lazy state loads now (html/#attr-img-loading).
            else if (attribute == "loading" && !willLazyLoad(page, element))
                resumeLazyLoad(page, element);
            return;
        }
        case PrDomTag_Source: {
            // A source of a media element is a candidate of its resource selection (html/#the-source-element).
            PrDomElement* parent = domElementFromNode(element->parent);
            bool media = parent != nullptr && (domIsHtml(parent, PrDomTag_Audio) || domIsHtml(parent, PrDomTag_Video));
            if (connection && media) {
                htmlMediaSourceInserted(parent, element);
                return;
            }
            // A source of a picture offers the images of the img elements after it (html/#reacting-to-dom-mutations).
            if (element->parent != nullptr &&
                    (connection || attribute == "srcset" || attribute == "sizes" || attribute == "media" || attribute == "type"))
                sourceChanged(page, element->parent, element->next);
            return;
        }
        case PrDomTag_Input:
            if (connection ? fresh && domElementIsImageButton(element) : attribute == "src" || attribute == "type") {
                if (domElementIsImageButton(element))
                    updateImage(page, element, domAttributeValue(element, "src"));
                else if (!fresh)
                    ++element->state->generation;
            }
            return;
        default:
            return;
    }
}

// Handles the removal of embedded content from `oldParent`. A source removed from a picture no longer offers the images
// of the img elements that followed it (html/#reacting-to-dom-mutations).
void embedRemoved(void* PR_NULLABLE context, PrDomElement* element, PrDomNode* oldParent, PrDomNode* PR_NULLABLE oldNext) {
    if (domIsHtml(element, PrDomTag_Source))
        sourceChanged(static_cast<PrHtmlPage*>(context), oldParent, oldNext);
}

// Handles the adoption of embedded content. An img element updates its image, because its URLs resolve against its new
// document and that document may be able to load it (html/#reacting-to-dom-mutations).
void embedAdopted(void* PR_NULLABLE context, PrDomElement* element) {
    if (domIsHtml(element, PrDomTag_Img))
        updateImageSource(static_cast<PrHtmlPage*>(context), element);
}

// Handles the adoption of embedded content by another document. An element that waits to load lazily waits no more on
// this page's lazy load intersection observer, which would keep it and its new document.
void embedAdoptedAway(void* PR_NULLABLE context, PrDomElement* element) {
    PrHtmlPage* page = static_cast<PrHtmlPage*>(context);
    if (page->lazyLoadObserver != nullptr)
        prCssIntersectionObserverUnobserve(page->lazyLoadObserver, element);
}

// Sets the width and height media features to `extent` (mediaqueries-5/#width, mediaqueries-5/#height).
void setExtentFeatures(PrHtmlPage* page, PrVec2 extent) {
    const PrCssDescriptor features[] = {PrCssDescriptor_MediaWidth, PrCssDescriptor_MediaHeight};
    const float sizes[] = {extent.x, extent.y};
    for (uint32_t i = 0; i < 2; ++i) {
        PrTextBuffer length = {};
        cssSerializeNumber(&length, double(sizes[i]));
        prTextBufferAppend(&length, "px");
        cssMediaEnvironmentSet(&page->window->media, features[i], prTextBufferView(&length));
        prTextBufferReset(&length);
    }
}

// Brings a frame up to date with its iframe in the parent's layout, which this brings up to date: its viewport is the
// iframe's content box, and its preferred color scheme is the scheme that the iframe uses
// (css-color-adjust-1/#color-scheme-page). A frame whose iframe has no box keeps its last viewport.
void updateFrameViewport(PrHtmlPage* page) {
    PrHtmlWindow* parentWindow = page->window->parent;
    PrHtmlPage* parent = parentWindow != nullptr ? htmlDocumentPage(parentWindow->document) : nullptr;
    if (parent == nullptr || parent->presentation == nullptr)
        return;
    PrDomElement* container = nullptr;
    for (uint32_t i = 0; i < parent->window->frames.count && container == nullptr; ++i) {
        if (parent->window->frames.data[i].window == page->window)
            container = parent->window->frames.data[i].container;
    }
    if (container == nullptr)
        return;
    cssPresentationFlush(parent->presentation);
    PrAppUserPreferences preferences = page->preferences;
    bool dark = cssPresentationUsesDarkScheme(parent->presentation, container);
    preferences.colorScheme = dark ? PrAppColorScheme_Dark : PrAppColorScheme_Light;
    if (preferences.colorScheme != page->preferences.colorScheme)
        prHtmlPageSetUserPreferences(page, &preferences);
    PrLayoutNode box = cssPresentationBox(parent->presentation, prDomElementAsNode(container));
    if (box == kPrLayoutNodeNone)
        return;
    PrLayoutRect content = prLayoutNodeReplacedContent(parent->presentation->tree, box);
    PrVec2 extent = prLayoutVecToPx(prLayoutRectExtent(content));
    if (extent.x > 0 && extent.y > 0)
        prHtmlPageSetViewport(page, extent);
}

// The document host's viewport (DomDocumentHost::viewport): the page's, after a frame's is brought up to date.
bool viewportNow(void* PR_NULLABLE context, PrVec2* out) {
    PrHtmlPage* page = static_cast<PrHtmlPage*>(context);
    updateFrameViewport(page);
    *out = htmlPageContainingExtent(page);
    return true;
}

// The document host's container (DomDocumentHost::sameOriginContainer): the element that holds the page's browsing
// context, if the document that holds it is same origin with the page's.
PrDomElement* PR_NULLABLE sameOriginContainer(void* PR_NULLABLE context) {
    PrHtmlWindow* window = static_cast<PrHtmlPage*>(context)->window;
    if (window->parent == nullptr || !htmlWindowIsSameOrigin(window, window->parent))
        return nullptr;
    return htmlFrameContainer(window->document);
}

// Brings the presentation of the window's document up to date, as a synchronous query needs
// (DomDocumentHost::updatePresentation), in the viewport that it has now. The content of an svg element whose box the
// layout resized is built for the box's new extent by a second update.
void updatePresentationNow(void* PR_NULLABLE context) {
    PrHtmlPage* page = static_cast<PrHtmlPage*>(context);
    PrCssPresentation* presentation = page->presentation;
    if (presentation == nullptr)
        return;
    PrVec2 containing{};
    viewportNow(page, &containing);
    PrLayoutVec extent = prLayoutVecFromPx(containing);
    PrLayoutVec viewport = prLayoutVecFromPx(htmlPageViewport(page));
    htmlPresentationUpdate(presentation, extent, viewport);
    if (cssPresentationSvgsResized(presentation))
        htmlPresentationUpdate(presentation, extent, viewport);
}

// Erases the listeners and event handlers of `root` and its shadow-including descendants.
void eraseListeners(PrDomNode* root) {
    for (PrDomNode* node = root; node != nullptr; node = domNodeNext(root, node)) {
        domListenersErase(node);
        if (PrDomElement* element = domElementFromNode(node)) {
            if (PrDomShadowRoot* shadow = domShadowRootOfHost(element))
                eraseListeners(shadow);
        }
    }
}

// html/#update-the-current-document-readiness
void setReadiness(PrDomDocument* document, DomReadiness readiness) {
    if (document->readiness == readiness)
        return;
    document->readiness = readiness;
    cssFontsReadinessChanged(document);
    domNotifyReadinessChanged(document);
    domEventFire(document, "readystatechange", domDocumentNow(document));
}

// Prepares the context's parser for `document`. The parser runs the scripts that it inserts if the host runs scripts.
void startParser(PrHtmlPage* page, PrDomDocument* document) {
    bool scripting = page->host.execute != nullptr;
    HtmlParseFlags flags = HtmlParseFlag_DeclarativeShadowRoots;
    if (scripting)
        flags |= HtmlParseFlag_Scripting;
    htmlParserInit(&page->parser, document, flags);
    page->parser.host = HtmlParserHost{page, scripting ? prepareScript : nullptr, changeEncoding};
}

// Starts the HTML parser of the window's document for input that a caller feeds: as a text document's
// (htmlParserOpenText) if its type is a text type, and otherwise as an HTML document's.
void openParser(PrHtmlPage* page) {
    PrDomDocument* document = page->window->document;
    startParser(page, document);
    if (loadKindOf(prRawStringView(&document->contentType)) == HtmlLoadKind_Text)
        htmlParserOpenText(&page->parser);
    else
        htmlParserOpen(&page->parser);
}

// Prepares the context's XML parser for the window's document. The parser runs the scripts that it closes if the host
// runs scripts.
void startXmlParser(PrHtmlPage* page) {
    DomXmlScripting scripting = {
        .context = page,
        .run = page->host.execute != nullptr ? prepareXmlScript : nullptr,
        .fragment = false,
    };
    domXmlBuilderInit(&page->xml, page->window->document, scripting, htmlXhtmlEntities());
}

// Returns true if script may open, write to or close the document. This holds for an HTML document whose markup
// insertion does not throw.
bool takesDynamicMarkup(const PrDomDocument* document) {
    return document->kind == DomDocumentKind_Html && document->throwOnDynamicMarkupInsertion == 0;
}

// Releases the scripts that the context waits to run, and their waits for module graphs, when its load is aborted or
// its document is replaced.
void releaseWaiting(PrHtmlPage* page) {
    if (page->blocking != nullptr)
        releaseScript(page->blocking);
    page->blocking = nullptr;
    for (uint32_t i = 0; i < page->deferred.count; ++i)
        releaseScript(page->deferred.data[i]);
    page->deferred.clear();
    for (uint32_t i = 0; i < page->soon.count; ++i)
        releaseScript(page->soon.data[i]);
    page->soon.clear();
    for (uint32_t i = 0; i < page->inOrder.count; ++i)
        releaseScript(page->inOrder.data[i]);
    page->inOrder.clear();
    for (uint32_t i = 0; i < page->moduleWaits.count;) {
        if (page->moduleWaits.data[i].script != nullptr)
            page->moduleWaits.erase(i);
        else
            ++i;
    }
    page->ending = false;
}

// Runs html/#the-end as far as it can go. The scripts that the parse deferred run in order, each once it is fetched and
// no style sheet blocks scripts. Then the document is notified that its content is loaded. Once nothing delays its load
// event, the document is complete. If `settleAtEnd` is set, the host first finishes the work that scripts left pending.
// Returns when it must wait for something, and continues when advance calls it again. Returns true if a frame of the
// context's window has a document whose load has not ended, which delays the window's load event
// (html/#delay-the-load-event).
bool framesLoading(const PrHtmlPage* page) {
    for (uint32_t i = 0; i < page->window->frames.count; ++i) {
        const PrHtmlPage* frame = htmlDocumentPage(page->window->frames.data[i].window->document);
        if (frame != nullptr && !frame->loadEnded)
            return true;
    }
    return false;
}

void continueEnd(PrHtmlPage* page);

// Ends the load of a frame's document for the element that holds the frame: the element's load event follows
// (html/#iframe-load-event-steps), and the end of the holder's own load goes on, which the frame delayed.
void frameLoadEnded(PrHtmlPage* page) {
    page->loadEnded = true;
    if (page->host.loaded != nullptr)
        page->host.loaded(page->host.context, page,
            page->endStatus != PrStatus_Ok ? page->endStatus : page->navigationFailure);
    PrHtmlWindow* parent = page->window->parent;
    PrHtmlPage* holder = parent != nullptr ? htmlDocumentPage(parent->document) : nullptr;
    if (holder == nullptr)
        return;
    for (uint32_t i = 0; i < parent->frames.count && !page->initialBlank; ++i) {
        if (parent->frames.data[i].window == page->window)
            queueElementEvent(holder, parent->frames.data[i].container, false);
    }
    continueEnd(holder);
}

void continueEnd(PrHtmlPage* page) {
    if (!page->ending || page->continuing)
        return;
    page->continuing = true;
    PrDomDocument* document = page->window->document;
    while (page->deferred.count != 0 && page->endStatus == PrStatus_Ok) {
        PreparedScript* script = page->deferred.data[0];
        if (!script->ready || cssDocumentHasBlockingSheet(document)) {
            page->continuing = false;
            return;
        }
        page->deferred.erase(0);
        page->endStatus = stopIfDiscarded(page, executeScript(page, script));
        releaseScript(script);
    }
    if (!page->contentLoaded) {
        page->contentLoaded = true;
        if (page->endStatus == PrStatus_Ok) {
            htmlPerformanceLoadMoment(page->window, PrHtmlPerformanceMoment_DomContentLoadedEventStart);
            domEventFire(document, "DOMContentLoaded", domDocumentNow(document), {.bubbles = true});
            htmlPerformanceLoadMoment(page->window, PrHtmlPerformanceMoment_DomContentLoadedEventEnd);
        }
        // A page discarded before now, or by a listener of DOMContentLoaded, ends without the steps that run its script
        // and without its load, whose tasks a discarded browsing context never runs.
        if (page->endStatus == PrStatus_Ok && !page->discarded && page->settleAtEnd && page->host.settle != nullptr) {
            page->settling = true;
            page->endStatus = page->host.settle(page->host.context, page);
            page->settling = false;
        }
    }
    if (page->endStatus == PrStatus_Ok && !page->discarded)
        htmlWindowRunLoadDelaying(page->window);
    // The document's content asks for the downloadable fonts that it uses once it is styled and laid out, and a font
    // that it asks for while it loads delays its load event, so that a script that runs at load measures the fonts that
    // the document uses rather than their fallbacks (css-fonts-4/#font-face-loading).
    if (page->endStatus == PrStatus_Ok && !page->discarded && page->presentation != nullptr) {
        RawArray<PrCssFontFace* PR_NONNULL> faces;
        cssDocumentFontFaces(document, &faces);
        bool unloaded = false;
        for (uint32_t i = 0; i < faces.count && !unloaded; ++i)
            unloaded = faces.data[i]->status == PrCssFontFaceStatus_Unloaded;
        faces.reset();
        if (unloaded)
            updatePresentationNow(page);
    }
    // The load event waits for the fetches that delay it, for the scripts that run as soon as possible, and for the
    // loads of its frames' documents.
    bool delayed =
        page->delayingFetches != 0 || page->soon.count != 0 || page->inOrder.count != 0 || framesLoading(page);
    if (page->endStatus == PrStatus_Ok && !page->discarded && delayed) {
        page->continuing = false;
        return;
    }
    // It waits for the tasks that delay it too, which cannot run during a task. A task queued after them goes on.
    if (page->endStatus == PrStatus_Ok && !page->discarded && page->window->delayingTasks != 0) {
        page->continuing = false;
        queueAdvance(page);
        return;
    }
    if (page->endStatus != PrStatus_Ok)
        releaseWaiting(page);
    page->ending = false;
    page->continuing = false;
    if (page->endStatus == PrStatus_Ok && !page->discarded) {
        fireElementEvents(page);
        // The load event is fired at the window with the legacy target override flag, so its target is the document.
        htmlPerformanceLoadMoment(page->window, PrHtmlPerformanceMoment_DomComplete);
        setReadiness(document, DomReadiness_Complete);
        htmlPerformanceLoadMoment(page->window, PrHtmlPerformanceMoment_LoadEventStart);
        domEventFire(page->window, "load", htmlWindowClockNow(page->window), {}, document);
        htmlPerformanceLoadMoment(page->window, PrHtmlPerformanceMoment_LoadEventEnd);
        htmlPerformanceQueueNavigation(page->window);
        // The document shows once it has loaded, unless a load handler replaced it or it already shows.
        if (!page->discarded && page->window->document == document && !document->pageShowing) {
            document->pageShowing = true;
            firePageTransition(page->window, "pageshow");
        }
    }
    page->completelyLoaded = true;
    frameLoadEnded(page);
}

// Runs html/#the-end once the parse of the window's document stops. The document becomes interactive, and the end goes
// as far as it can (continueEnd). Returns the failure of a script that it ran, or `status`, the status of the parse. A
// parse that a script started does not settle, since that script is still running.
PrStatus finishParse(PrHtmlPage* page, PrStatus status, bool settle) {
    htmlPerformanceLoadMoment(page->window, PrHtmlPerformanceMoment_DomInteractive);
    setReadiness(page->window->document, DomReadiness_Interactive);
    page->ending = true;
    page->contentLoaded = false;
    page->settleAtEnd = settle;
    page->endStatus = status;
    continueEnd(page);
    return page->endStatus;
}

// Finishes a script-created parser whose input is closed and which has parsed to its end. The parser releases its
// document, and the parse ends (html/#the-end). An iframe that holds the window runs its load event steps
// (html/#iframe-load-event-steps).
PrStatus finishScriptCreated(PrHtmlPage* page) {
    PrStatus status = page->parser.status;
    htmlParserReset(&page->parser);
    page->scriptCreated = false;
    return finishParse(page, status, false);
}

// Parses the contents of a script-created parser's input, and finishes the parser if its input is closed and parsed.
PrStatus runScriptCreated(PrHtmlPage* page, void (*step)(HtmlParser* parser, PrStringView text), PrStringView text) {
    page->parsing = true;
    step(&page->parser, text);
    page->parsing = false;
    if (page->parser.status != PrStatus_Ok || (!page->parser.tokenizer.open && page->parser.stopped))
        return finishScriptCreated(page);
    return PrStatus_Ok;
}

void closeStep(HtmlParser* parser, PrStringView) {
    htmlParserClose(parser);
}

// Returns the first language tag of a Content-Language header's value, or the null view if it names none.
PrStringView firstLanguage(PrStringView header) {
    PrStringView first = stringTrimBy(prStringSlice(header, 0, prStringFindByte(header, ',')), prAsciiIsSpace);
    return first.size != 0 ? first : PrStringView{nullptr, 0};
}

// Gives `window` what every window of the page shares: the host's clock and services. Starts the window's clock.
void shareWithWindow(PrHtmlPage* page, PrHtmlWindow* window) {
    PR_ASSERT(page->host.clock != nullptr || page->host.agent != nullptr);
    window->clock = page->host.clock != nullptr ? page->host.clock : prDomAgentClock(page->host.agent);
    window->storage[PrHtmlStorageKind_Local].provider = page->host.localStorage;
    window->storage[PrHtmlStorageKind_Session].provider = page->host.sessionStorage;
    window->renderer = page->host.renderer;
    window->images = page->host.images;
    window->textures = page->host.textures;
    window->mediaCodec = page->host.media;
    window->mixer = page->host.mixer;
    if (page->host.fetcher != nullptr)
        window->userAgent = prFetchNetworkUserAgent(page->host.fetcher);
    window->navigatorCompatibilityMode = page->host.navigatorCompatibilityMode;
    prRawStringReset(&window->languages);
    window->languages = prRawStringClone(&page->languages);
    window->animationFrames = page->host.animationFrames;
    htmlWindowStartClock(window);
}

// Closes the page's window. Its host learns of it first, and then the window's tasks, timers, media, listeners and
// storage objects go. The window lives on while references to it remain.
void closeWindow(PrHtmlPage* page) {
    htmlPerformanceReset(&page->window->performance);
    htmlWindowRevokeObjectUrls(page->window);
    if (page->host.windowClosed != nullptr)
        page->host.windowClosed(page->host.context, page);
    PrHtmlWindow* window = page->window;
    htmlWindowClearTasks(window);
    htmlMediaReset(window);
    htmlCanvasReset(window);
    htmlPdfReset(window);
    htmlRenderBlockingReset(window);
    domListenersDestroy(window->listeners);
    window->listeners = nullptr;
    for (PrHtmlPreferenceObject& preference : window->preferences) {
        domListenersDestroy(preference.listeners);
        preference.listeners = nullptr;
    }
    domListenersDestroy(window->performance.listeners);
    window->performance.listeners = nullptr;
    domListenersDestroy(window->orientation.listeners);
    window->orientation.listeners = nullptr;
    prRawStringReset(&window->referrer);
    prRawStringReset(&window->domain);
    prRawStringReset(&window->languages);
    for (PrHtmlStorage& storage : window->storage)
        htmlStorageReset(&storage);
}

// Replaces the page's window, which closeWindow closed, with the window of the document that a navigation commits
// (html/#initialise-the-document-object). The new window has the page's agent, session history and parent, and the
// media environment of the window before it, without the preferences that its scripts overrode. The parent's record of
// the iframe names the new window.
void replaceWindow(PrHtmlPage* page) {
    PrHtmlWindow* closed = page->window;
    PrHtmlWindow* window = htmlWindowCreate();
    window->context = page->context;
    htmlBrowsingContextRetain(page->context);
    page->context->window = window;
    shareWithWindow(page, window);
    page->initialBlank = false;
    window->agent = closed->agent;
    window->history = closed->history;
    window->historyNavigable = closed->historyNavigable;
    window->parent = closed->parent;
    if (window->parent != nullptr)
        domEventTargetRetain(window->parent);
    window->sandbox = closed->sandbox;
    window->media = closed->media;
    for (CssMediaValue& value : window->media.overrides)
        value.keyword = PrCssKeyword_Unknown;
    // A load whose input still arrives, such as one that a meta element restarts in another charset, goes on in the new
    // window's document.
    window->streaming = closed->streaming;
    if (window->parent != nullptr) {
        for (uint32_t i = 0; i < window->parent->frames.count; ++i) {
            if (window->parent->frames.data[i].window == closed)
                window->parent->frames.data[i].window = window;
        }
    }
    page->window = window;
    // The pages of the closed window's frames live on until this page is destroyed (discardPage), past the window that
    // their own windows name as their parent, which may be freed here. Each revokes what it holds under that window's
    // origin now, and has no parent from here on.
    for (uint32_t i = 0; i < page->children.count; ++i) {
        PrHtmlWindow* frame = page->children.data[i]->window;
        if (frame->parent != closed)
            continue;
        htmlWindowRevokeObjectUrls(frame);
        frame->parent = nullptr;
    }
    htmlImagesDrop(closed);
    domEventTargetRelease(closed);
}

// Returns the measurements of the fetch that is loading the page's document so far. Returns false if no fetch is.
bool documentFetchReport(PrHtmlPage* page, HtmlResourceReport* out);

void resetResponses(RawArray<HtmlNavigationResponse>* responses);

// Returns true if the environment of a document at `url` that `page` commits is a secure context
// (html/#secure-context), where `creator` is the window that gives a document at about:blank its origin. A nested
// document's top-level creation URL is the URL of its top-level window's document. A top-level document at about:blank
// takes the secureness of its creator, the document whose origin it has, so that a window reused for a later document
// of that origin keeps the secureness that its realm was created with.
bool isSecureDocument(const PrHtmlPage* page, const PrUrl* url, const PrHtmlWindow* PR_NULLABLE creator) {
    if (const PrHtmlWindow* parent = page->window->parent)
        return htmlTopWindow(parent)->secureContext;
    if (creator != nullptr && isBlank(url))
        return creator->secureContext;
    return prUrlScheme(url) != "data" && prUrlIsPotentiallyTrustworthy(url);
}

// Applies the opener policies of `responses`, a top-level navigation's redirects and its final response, in turn
// (html/#coop-enforce): each against the one before it, the first against the page's document. Returns whether any of
// them requires a browsing context group switch, and the policy of the last, for the commit (beginDocument).
HtmlOpenerPolicyResult enforceOpenerPolicies(const PrHtmlPage* page, const RawArray<HtmlNavigationResponse>& responses) {
    PrRawString origin = htmlWindowOrigin(page->window);
    HtmlOpenerPolicyResult result{.policy = page->window->openerPolicy};
    bool initialBlank = !page->loaded;
    for (const HtmlNavigationResponse& response : responses) {
        PrUrl* url = nullptr;
        if (prUrlCreate(prRawStringView(&response.url), nullptr, PrCharset_Utf8, &url) != PrStatus_Ok)
            continue;
        PrRawString responseOrigin = prUrlOrigin(url);
        // A response's reserved environment is a top-level one, which is secure if its URL is potentially trustworthy.
        bool secure = prUrlIsPotentiallyTrustworthy(url);
        PrFetchEmbedderPolicy embedderPolicy = htmlEmbedderPolicyParse(prRawStringView(&response.embedderPolicy), secure);
        HtmlOpenerPolicy responsePolicy = htmlOpenerPolicyParse(prRawStringView(&response.openerPolicy), embedderPolicy, secure);
        prUrlDestroy(url);
        result.switches = result.switches || htmlOpenerPolicySwitches(initialBlank, prRawStringView(&origin),
            result.policy, prRawStringView(&responseOrigin), responsePolicy);
        prRawStringReset(&origin);
        origin = responseOrigin;
        result.policy = responsePolicy;
    }
    prRawStringReset(&origin);
    return result;
}

// Gives the page a new browsing context in a group of its own, which the document that it commits next shows
// (html/#obtain-browsing-context-navigation). The context that it showed is discarded, with its opener and its group:
// the scripts that hold it see it closed.
void switchBrowsingContext(PrHtmlPage* page, HtmlOpenerPolicy policy) {
    HtmlBrowsingContext* previous = page->context;
    page->context = htmlBrowsingContextCreate(page, HtmlBrowsingContextKind_TopLevel, nullptr);
    page->context->popupSandbox = page->window->sandbox;
    // html/#obtain-browsing-context-navigation leaves the choice between logical and concrete isolation to the
    // implementation. The engine chooses concrete, which grants the cross-origin isolated capability.
    page->context->group->crossOriginIsolated = policy == HtmlOpenerPolicy_SameOriginPlusCoep;
    htmlBrowsingContextDiscard(previous);
    htmlBrowsingContextRelease(previous);
}

// Returns true if the document at `url`, whose origin comes from `creator` if it is at about:blank, reuses the window
// of the page's initial about:blank. That requires the same origin (html/#initialise-the-document-object), and the same
// secureness (isSecureDocument), which the window's realm was created with. A document at about:srcdoc, or at
// about:blank with no creator, inherits the origin of the initial about:blank. Any other document has its URL's origin,
// which never matches the opaque origin of a host-created top-level about:blank. A document for inline content has an
// opaque origin of its own (html/#navigate-ua-inline), which matches none.
bool keepsInitialWindow(const PrHtmlPage* page, const PrUrl* url, const PrHtmlWindow* PR_NULLABLE creator, bool secure,
        bool inlineContent) {
    const PrHtmlWindow* window = page->window;
    if (page->loaded || inlineContent || secure != window->secureContext)
        return false;
    if (isSrcdoc(url))
        return true;
    if (isBlank(url))
        return creator == nullptr || htmlWindowIsSameOrigin(creator, window);
    PrRawString initial = htmlWindowOrigin(window);
    PrRawString origin = prUrlOrigin(url);
    bool same = htmlOriginIsSame(prRawStringView(&initial), prRawStringView(&origin));
    prRawStringReset(&initial);
    prRawStringReset(&origin);
    return same;
}

// Returns the embedder policy of the document at `url` that the page commits, whose response's
// Cross-Origin-Embedder-Policy is `header`, and whose environment is `secure` (htmlDocumentEmbedderPolicy).
PrFetchEmbedderPolicy documentEmbedderPolicy(const PrHtmlPage* page, const PrUrl* url, PrStringView header, bool secure) {
    const PrHtmlWindow* parent = page->window->parent;
    PrFetchEmbedderPolicy parentPolicy = parent != nullptr ? parent->embedderPolicy : page->initiatorEmbedderPolicy;
    return htmlDocumentEmbedderPolicy(url, header, page->initiatorEmbedderPolicy, parentPolicy, secure);
}

// Starts a new document at `url` for a load of a response with `headers`. The window's last document is discarded, and
// the new document is loading in a new window, unless it takes the window of an initial about:blank. A response without
// a Content-Type is HTML.
PrStatus beginDocument(PrHtmlPage* page, PrStringView url, const PrHtmlResponseHeaders* PR_NULLABLE headers) {
    PrHtmlResponseHeaders given = headers != nullptr ? *headers : PrHtmlResponseHeaders{};
    PrStringView contentType = given.contentType.data != nullptr ? given.contentType : "text/html";
    // The error page of a failed navigation and the PDF viewer's document display inline content that doesn't have a
    // DOM (html/#navigate-ua-inline), in an HTML document of an opaque origin of its own.
    bool error = page->navigationFailure != PrStatus_Ok;
    bool inlineContent = error || loadKindOf(contentType) == HtmlLoadKind_Pdf;
    if (inlineContent)
        contentType = "text/html";
    PrUrl* documentUrl = nullptr;
    PrStatus status = prUrlCreate(url, nullptr, PrCharset_Utf8, &documentUrl);
    if (status != PrStatus_Ok)
        return status;
    // The document that the window showed unloads, with those of its frames, before the new one takes its place. Its
    // handlers may remove the frame that holds the page, which then takes no document.
    unloadDocumentAndDescendants(page);
    if (page->discarded) {
        prUrlDestroy(documentUrl);
        return PrStatus_InvalidState;
    }
    if (page->scriptCreated) {
        htmlParserReset(&page->parser);
        page->scriptCreated = false;
    }
    // What the outgoing document started goes with it, whether or not it loaded, as an initial about:blank that a
    // script of its opener ran in may have imported a module: its fetches, its module map, whose waiting imports learn
    // that it is lost before its window closes, and its events.
    dropMarkdown(page);
    dropFetches(page);
    domXmlBuilderReset(&page->xml);
    dropAvailableImages(page);
    releaseWaiting(page);
    dropModules(page);
    dropElementEvents(page);
    // A top-level document takes the opener policy of its response, which may move it to a new browsing context. A
    // nested document has none (html/#obtain-coop).
    bool topLevel = page->window->parent == nullptr;
    if (topLevel && !page->hasOpenerPolicyResult) {
        RawArray<HtmlNavigationResponse> responses;
        responses.push(HtmlNavigationResponse{
            .url = prUrlSerialize(documentUrl, PrUrlSerialization_ExcludeFragment),
            .openerPolicy = prRawStringCopy(given.crossOriginOpenerPolicy),
            .embedderPolicy = prRawStringCopy(given.crossOriginEmbedderPolicy),
            .resourcePolicy = prRawStringNull(),
        });
        page->openerPolicyResult = enforceOpenerPolicies(page, responses);
        resetResponses(&responses);
    }
    // A nested document keeps the opener policy that its navigable's initial about:blank inherited
    // (html/#creating-a-new-browsing-context), since only a top-level navigation obtains one (html/#obtain-coop).
    HtmlOpenerPolicy openerPolicy = topLevel ? page->openerPolicyResult.policy : page->window->openerPolicy;
    bool switches = topLevel && page->openerPolicyResult.switches;
    page->hasOpenerPolicyResult = false;
    // A document at about:blank takes its origin from the window that started its navigation.
    PrHtmlWindow* initiator = page->initiator;
    page->initiator = nullptr;
    PrHtmlWindow* creator = isBlank(documentUrl) ? initiator : nullptr;
    // html/#concept-document-about-base-url: an about:srcdoc document's is its container's base URL, and an about:blank
    // one's its creator's, or its container's for a frame's initial document, as they are now.
    PrUrl* aboutBaseUrl = nullptr;
    PrHtmlWindow* parent = page->window->parent;
    if (isSrcdoc(documentUrl) && parent != nullptr)
        aboutBaseUrl = domDocumentBaseUrl(parent->document);
    else if (isBlank(documentUrl) && creator != nullptr)
        aboutBaseUrl = domDocumentBaseUrl(creator->document);
    else if (isBlank(documentUrl) && parent != nullptr && page->initialBlank)
        aboutBaseUrl = domDocumentBaseUrl(parent->document);
    if (creator == nullptr)
        domEventTargetRelease(initiator);
    bool secure = isSecureDocument(page, documentUrl, creator);
    PrFetchEmbedderPolicy embedderPolicy = documentEmbedderPolicy(page, documentUrl, given.crossOriginEmbedderPolicy, secure);
    if (switches)
        switchBrowsingContext(page, openerPolicy);
    // html/#resetBCName: a top-level browsing context loses its name when an opener policy moves it to a new group. It
    // also loses its name when it commits a document whose origin differs from the previous document's, unless it is an
    // auxiliary context that still has its opener. The first document after the initial about:blank keeps the name that
    // the context was opened with. An about: document inherits its origin, so it never resets the name.
    HtmlBrowsingContext* context = page->context;
    bool reset = switches;
    if (topLevel && page->loaded && prUrlScheme(documentUrl) != "about" &&
            !(context->auxiliary && context->opener != nullptr)) {
        PrRawString before = htmlWindowOrigin(page->window);
        PrRawString after = prUrlOrigin(documentUrl);
        reset = reset || !htmlOriginIsSame(prRawStringView(&before), prRawStringView(&after));
        prRawStringReset(&before);
        prRawStringReset(&after);
    }
    if (reset)
        prRawStringReset(&page->targetName);
    bool replacing = switches || !keepsInitialWindow(page, documentUrl, creator, secure, inlineContent);
    if (replacing) {
        closeWindow(page);
        htmlDocumentSetReplaced(page->window->document);
        discardDocument(page);
        replaceWindow(page);
        newDocument(page);
        page->window->creator = creator;
        page->window->secureContext = secure;
    } else if (creator != nullptr) {
        domEventTargetRelease(creator);
    }
    PrDomDocument* document = page->window->document;
    prUrlDestroy(document->url);
    document->url = documentUrl;
    prUrlDestroy(document->aboutBaseUrl);
    document->aboutBaseUrl = aboutBaseUrl;
    page->window->openerPolicy = openerPolicy;
    page->window->embedderPolicy = embedderPolicy;
    page->window->errorDocument = error;
    page->window->inlineContent = inlineContent;
    // The host is told about a new window only after its document has its URL, because the URL decides what the
    // window's realm exposes.
    if (replacing && page->host.windowOpened != nullptr)
        page->host.windowOpened(page->host.context, page);
    // The document takes its entry in the session history, and the history state is the entry's.
    PrRawString committed = prUrlSerialize(documentUrl, PrUrlSerialization_Whole);
    PrHtmlNavigationType navigationType = PrHtmlNavigationType_Navigate;
    if (page->nextCommit == HtmlHistoryCommit_Traverse)
        navigationType = PrHtmlNavigationType_BackForward;
    else if (page->nextCommit == HtmlHistoryCommit_Reload)
        navigationType = PrHtmlNavigationType_Reload;
    // A frame's initial about:blank, which its container loads before any other document, keeps its initial entry.
    HtmlHistoryCommit commit = page->initialBlank && !page->loaded ? HtmlHistoryCommit_Initial : page->nextCommit;
    page->completelyLoaded = false;
    page->window->historyDocument = htmlHistoryCommit(page->window->history, page->window->historyNavigable,
        prRawStringView(&committed), commit, page->nextStep);
    page->nextCommit = HtmlHistoryCommit_Push;
    ++page->window->historyGeneration;
    htmlWindowStartClock(page->window);
    HtmlResourceReport report{};
    bool fetched = documentFetchReport(page, &report);
    // The time origin is the start of the navigation, which the fetch began.
    if (fetched)
        htmlWindowBackdateClock(page->window, report.requested);
    PrStringView committedUrl = prRawStringView(&committed);
    htmlPerformanceBeginNavigation(page->window, committedUrl, fetched ? &report : nullptr, navigationType);
    // The document's referrer is what its request sent. A srcdoc document's is its container's URL.
    prRawStringReset(&page->window->referrer);
    if (fetched && report.sentReferrer.data != nullptr)
        page->window->referrer = prRawStringCopy(report.sentReferrer);
    else if (!fetched && page->window->parent != nullptr && prRawStringView(&committed) == "about:srcdoc")
        page->window->referrer = prUrlSerialize(page->window->parent->document->url, PrUrlSerialization_Whole);
    // A response's policy is the document's (html/#initialise-the-document-object).
    document->referrerPolicy = PrFetchReferrerPolicy_Default;
    PrStringView policies = given.referrerPolicy;
    size_t policyStart = 0;
    for (size_t at = 0; at <= policies.size && policies.data != nullptr; ++at) {
        if (at == policies.size || policies.data[at] == ',') {
            domReferrerPolicyFromToken(prStringTrim(prStringSlice(policies, policyStart, at - policyStart)),
                &document->referrerPolicy);
            policyStart = at + 1;
        }
    }
    prRawStringReset(&committed);
    bool replaces = commit != HtmlHistoryCommit_Initial && page->showedDocument;
    page->showedDocument |= commit != HtmlHistoryCommit_Initial;
    if (page->host.documentCommitted != nullptr)
        page->host.documentCommitted(page->host.context, page, replaces);
    page->window->revealing = true;
    document->kind = prMimeTypeIsXml(contentType) ? DomDocumentKind_Xml : DomDocumentKind_Html;
    PrTextBuffer essence = {};
    prTextBufferAppend(&essence, prMimeTypeEssenceFromString(contentType));
    prTextBufferAsciiLower(&essence);
    prRawStringReset(&document->contentType);
    document->contentType = prTextBufferTake(&essence);
    page->markdownOptions = markdownOptionsOf(contentType);
    prRawStringReset(&document->languagePragma);
    prRawStringReset(&document->languageHeader);
    PrStringView language = firstLanguage(given.contentLanguage);
    if (language.data != nullptr)
        document->languageHeader = prRawStringCopy(language);
    page->locationAt = 0;
    page->line = 1;
    page->column = 1;
    page->loaded = true;
    page->loadEnded = false;
    document->readiness = DomReadiness_Loading;
    return PrStatus_Ok;
}

// Loads the window's new document as a media document (html/#read-media), whose body holds one element of `tag` with
// the document's URL as its source, and stops its parse. The element fetches the resource itself, so the response's
// bytes are not read. Returns the status of the end of the load (finishParse).
PrStatus loadMediaDocument(PrHtmlPage* page, PrDomTag tag) {
    PrDomDocument* document = page->window->document;
    page->loading = true;
    document->quirks = DomQuirks_No;
    PrDomElement* html = domElementCreate(document, PrDomNamespace_Html, PrDomTag_Html, PrStringView{});
    domInsert(document, html, nullptr);
    domInsert(html, domElementCreate(document, PrDomNamespace_Html, PrDomTag_Head, PrStringView{}), nullptr);
    PrDomElement* body = domElementCreate(document, PrDomNamespace_Html, PrDomTag_Body, PrStringView{});
    domInsert(html, body, nullptr);
    PrDomElement* host = domElementCreate(document, PrDomNamespace_Html, tag, PrStringView{});
    PrRawString source = prUrlSerialize(document->url, PrUrlSerialization_Whole);
    domSetAttribute(host, PrDomNamespace_None, "src", prRawStringView(&source));
    prRawStringReset(&source);
    domInsert(body, host, nullptr);
    PrStatus status = finishParse(page, PrStatus_Ok, true);
    page->loading = false;
    return status;
}

// Loads the window's new document as the PDF viewer's document of the PDF `bytes` (html_pdf.h), which acts as if its
// parse stopped (html/#navigate-ua-inline). Returns the status of the end of the load (finishParse).
PrStatus loadPdfDocument(PrHtmlPage* page, PrStringView bytes) {
    page->loading = true;
    htmlPdfLoad(page, bytes);
    PrStatus status = finishParse(page, PrStatus_Ok, true);
    page->loading = false;
    return status;
}

// Runs the XML parse of the window's document as far as its input has arrived, and returns its status. A document that
// is not well-formed shows its error once its parse ends, and its load goes on as for any other document, with Ok.
PrStatus runXmlParser(PrHtmlPage* page) {
    page->parsing = true;
    PrStatus status = prXmlParserRun(page->xml.parser);
    page->parsing = false;
    if (status != PrStatus_Syntax)
        return status;
    htmlShowXmlError(page->window->document, prXmlParserError(page->xml.parser));
    return PrStatus_Ok;
}

// Continues a load of a whole source in tasks, in the same way as a streamed load whose bytes have all arrived and been
// decoded: a parse that waits for a script.
void continueInTasks(PrHtmlPage* page, PrStringView source) {
    page->window->streaming = true;
    prTextBufferClear(&page->streamInput);
    prTextBufferAppend(&page->streamInput, source);
    page->streamRead = page->streamInput.size;
    page->streamEnded = true;
    page->streamQueued = false;
    page->streamSniffed = true;
    page->streamFlushed = true;
    page->loading = false;
}

// Returns the charset that the Content-Type of a load's response names, or PrCharset_None.
PrCharset transportCharsetOf(const PrHtmlResponseHeaders* PR_NULLABLE headers) {
    if (headers == nullptr || headers->contentType.data == nullptr)
        return PrCharset_None;
    return prMimeTypeCharsetFromString(headers->contentType);
}

// Starts the load's document again, to parse its bytes in the charset that a meta element named
// (html/#change-the-encoding). The new document replaces the old, as a navigation to it that replaces the old entry
// would. The parse is certain of the new charset.
PrStatus restartDocument(PrHtmlPage* page) {
    PrCharset charset = page->reparse;
    page->reparse = PrCharset_None;
    PrDomDocument* old = page->window->document;
    PrRawString url = prUrlSerialize(old->url, PrUrlSerialization_Whole);
    PrRawString contentType = prRawStringClone(&old->contentType);
    PrRawString language = prRawStringClone(&old->languageHeader);
    PrHtmlResponseHeaders headers = {prRawStringView(&contentType), prRawStringView(&language), PrStringView{nullptr, 0}};
    htmlParserReset(&page->parser);
    PrStatus status = beginDocument(page, prRawStringView(&url), &headers);
    prRawStringReset(&url);
    prRawStringReset(&contentType);
    prRawStringReset(&language);
    if (status == PrStatus_Ok)
        startDecoder(page, charset, HtmlConfidence_Certain);
    return status;
}

// Parses the whole source of a load as HTML, decoded in the load's charset.
void parseHtmlSource(PrHtmlPage* page, PrStringView source) {
    PrDomDocument* document = page->window->document;
    PrRawString decoded = {};
    page->loadSource = source;
    page->parsing = true;
    PrStringView text = prCharsetDecodeView(&page->decoder, source, PrCharsetInput_Final, &decoded);
    if (loadKindOf(prRawStringView(&document->contentType)) == HtmlLoadKind_Text) {
        // A text document runs no script, so its parse never pauses.
        openParser(page);
        htmlParserAppend(&page->parser, text);
        htmlParserClose(&page->parser);
    } else {
        startParser(page, document);
        htmlParse(&page->parser, text);
    }
    page->parsing = false;
    page->loadSource = PrStringView{nullptr, 0};
    prRawStringReset(&decoded);
}

// The maximum number of bytes of a streamed document that one task parses, so that rendering opportunities come between
// tasks.
constexpr uint32_t kStreamSlice = 16 * 1024;

void parseStream(void* data);

// Queues a task to parse what has arrived of a streamed load, unless such a task is already queued.
void queueStream(PrHtmlPage* page) {
    if (page->streamQueued)
        return;
    page->streamQueued = true;
    htmlWindowQueueTask(page->window, parseStream, page, nullptr, true);
}

// Ends a load whose parse ran in tasks, by stopping the parse (html/#the-end).
void endStream(PrHtmlPage* page, PrStatus status) {
    page->window->streaming = false;
    prTextBufferReset(&page->streamInput);
    page->streamRead = 0;
    if (page->window->document->kind == DomDocumentKind_Html)
        htmlParserReset(&page->parser);
    domXmlBuilderReset(&page->xml);
    finishParse(page, status, true);
}

// Parses a streamed load's bytes again from the start, in the charset that a meta element named.
void restartStream(PrHtmlPage* page) {
    PrStatus status = restartDocument(page);
    if (status != PrStatus_Ok) {
        endStream(page, status);
        return;
    }
    openParser(page);
    page->streamRead = 0;
    page->streamFlushed = false;
    page->streamQueued = false;
    queueStream(page);
}

// Returns the charset that a Markdown load's bytes decode in: the one that a byte order mark gives, or else the one
// that the response's Content-Type names, which RFC 7763 makes the charset parameter of text/markdown, or else UTF-8.
// The HTML prescan does not apply, since Markdown has no meta element to declare a charset.
PrCharset markdownCharsetOf(const PrHtmlPage* page, PrStringView bytes) {
    PrCharset charset = prCharsetSniffBom(bytes);
    if (charset == PrCharset_None)
        charset = page->transportCharset;
    return charset != PrCharset_None ? charset : PrCharset_Utf8;
}

// Decodes the next slice of what has arrived of a streamed Markdown document and builds it, which runs no script that
// could pause it, and queues the task again while more remains. Once the input has ended and has been built, the load
// ends.
void parseMarkdownStream(PrHtmlPage* page, PrStringView input) {
    if (!page->streamSniffed) {
        if (!page->streamEnded && !prCharsetIsBomDecided(input))
            return;
        startDecoder(page, markdownCharsetOf(page, input), HtmlConfidence_Certain);
        page->streamSniffed = true;
    }
    uint32_t end;
    if (page->streamRead + kStreamSlice < input.size)
        end = page->streamRead + kStreamSlice;
    else
        end = uint32_t(input.size);
    bool last = page->streamEnded && end == input.size;
    if (end > page->streamRead || (last && !page->streamFlushed)) {
        PrRawString decoded = {};
        PrStringView text = prCharsetDecodeView(&page->decoder, prStringSlice(input, page->streamRead,
            end - page->streamRead), last ? PrCharsetInput_Final : PrCharsetInput_Partial, &decoded);
        page->streamRead = end;
        page->streamFlushed = last;
        page->parsing = true;
        htmlMarkdownBuilderAppend(page->markdown, text);
        if (last)
            htmlMarkdownBuilderEnd(page->markdown);
        page->parsing = false;
        prRawStringReset(&decoded);
    }
    if (last) {
        dropMarkdown(page);
        endStream(page, PrStatus_Ok);
    } else if (page->streamRead < input.size) {
        queueStream(page);
    }
}

// Runs the XML parse as far as its input has arrived. The load ends once the parse ends. Otherwise the parse continues
// in a task while more of the load's bytes are to be decoded, or its end is yet to be given to the parser, unless a
// script paused it. The load's input may have ended while the parse was paused.
void continueXml(PrHtmlPage* page) {
    PrStatus status = runXmlParser(page);
    if (prXmlParserIsEnded(page->xml.parser))
        endStream(page, status);
    else if (!prXmlParserIsPaused(page->xml.parser) && (page->streamRead < page->streamInput.size ||
            (page->streamEnded && !page->streamFlushed)))
        queueStream(page);
}

// Decodes the next slice of what has arrived of a streamed XML document and parses it. The charset is decided before
// any of the document is decoded, from its byte order mark, its Content-Type or its XML declaration (domXmlCharset).
void parseXmlStream(PrHtmlPage* page, PrStringView input) {
    if (!page->streamSniffed) {
        PrCharset charset = PrCharset_None;
        if (!domXmlCharset(input, page->transportCharset, page->streamEnded, &charset))
            return;
        startDecoder(page, charset, HtmlConfidence_Certain);
        page->streamSniffed = true;
    }
    uint32_t end;
    if (page->streamRead + kStreamSlice < input.size)
        end = page->streamRead + kStreamSlice;
    else
        end = uint32_t(input.size);
    bool last = page->streamEnded && end == input.size;
    if (end > page->streamRead || (last && !page->streamFlushed)) {
        PrRawString decoded = {};
        PrStringView text = prCharsetDecodeView(&page->decoder, prStringSlice(input, page->streamRead,
            end - page->streamRead), last ? PrCharsetInput_Final : PrCharsetInput_Partial, &decoded);
        page->streamRead = end;
        page->streamFlushed = last;
        prXmlParserAppend(page->xml.parser, text);
        if (last)
            prXmlParserEnd(page->xml.parser);
        prRawStringReset(&decoded);
    }
    continueXml(page);
}

// A task of a streamed load. Decodes and parses the next slice of what has arrived, and queues itself again while more
// remains. Once the input has ended and has been parsed, the parse stops.
void parseStream(void* data) {
    PrHtmlPage* page = static_cast<PrHtmlPage*>(data);
    page->streamQueued = false;
    // A parse that a script paused continues once the script runs (resumeParse).
    if (!page->window->streaming || parsePaused(page))
        return;
    PrStringView input = prTextBufferView(&page->streamInput);
    if (page->streamPdf) {
        if (!page->streamEnded)
            return;
        page->window->streaming = false;
        page->streamPdf = false;
        PrTextBuffer bytes = page->streamInput;
        page->streamInput = PrTextBuffer{};
        page->streamRead = 0;
        loadPdfDocument(page, prTextBufferView(&bytes));
        prTextBufferReset(&bytes);
        return;
    }
    if (page->window->document->kind == DomDocumentKind_Xml) {
        parseXmlStream(page, input);
        return;
    }
    if (page->reparse != PrCharset_None) {
        restartStream(page);
        return;
    }
    if (page->markdown != nullptr) {
        parseMarkdownStream(page, input);
        return;
    }
    if (!page->streamSniffed) {
        if (!sniffCharset(page, input, page->streamEnded))
            return;
        page->streamSniffed = true;
    }
    uint32_t end;
    if (page->streamRead + kStreamSlice < input.size)
        end = page->streamRead + kStreamSlice;
    else
        end = uint32_t(input.size);
    bool last = page->streamEnded && end == input.size;
    if (end > page->streamRead || (last && !page->streamFlushed)) {
        PrRawString decoded = {};
        PrStringView text = prCharsetDecodeView(&page->decoder, prStringSlice(input, page->streamRead,
            end - page->streamRead), last ? PrCharsetInput_Final : PrCharsetInput_Partial, &decoded);
        page->streamRead = end;
        page->streamFlushed = last;
        page->parsing = true;
        htmlParserAppend(&page->parser, text);
        page->parsing = false;
        prRawStringReset(&decoded);
        if (page->reparse != PrCharset_None) {
            restartStream(page);
            return;
        }
        if (page->parser.status != PrStatus_Ok) {
            endStream(page, page->parser.status);
            return;
        }
        if (page->parser.paused)
            return;
    }
    if (page->streamRead < page->streamInput.size) {
        queueStream(page);
        return;
    }
    if (page->streamEnded) {
        page->parsing = true;
        htmlParserClose(&page->parser);
        page->parsing = false;
        if (page->parser.status != PrStatus_Ok || page->parser.stopped)
            endStream(page, page->parser.status);
    }
}

// Continues a parse once the script that paused it has run. The parse goes as far as its input reaches, then continues
// in tasks as more input arrives, and runs to its end if its input has ended.
void resumeParse(PrHtmlPage* page) {
    if (page->window->document->kind == DomDocumentKind_Xml) {
        continueXml(page);
        return;
    }
    page->parsing = true;
    htmlParserResume(&page->parser);
    page->parsing = false;
    HtmlParser* parser = &page->parser;
    if (page->scriptCreated) {
        if (parser->status != PrStatus_Ok || (!parser->tokenizer.open && parser->stopped))
            finishScriptCreated(page);
        return;
    }
    // A parse that a change of encoding abandoned starts again in a task of its own.
    if (page->reparse != PrCharset_None)
        queueStream(page);
    else if (parser->status != PrStatus_Ok || parser->stopped)
        endStream(page, parser->status);
    else if (!parser->paused)
        queueStream(page);
}

// Runs what has become ready. This is the pending parsing-blocking script, once it is fetched and no style sheet blocks
// scripts, after which the parse continues. It is also the scripts to run as soon as possible that have been fetched,
// and the rest of the end of a load.
void advance(PrHtmlPage* page) {
    if (page->parsing || page->runningScript)
        return;
    PreparedScript* script = page->blocking;
    if (script != nullptr && script->ready && !cssDocumentHasBlockingSheet(page->window->document)) {
        page->blocking = nullptr;
        page->parsing = true;
        // The parse that the script paused goes on within it as the script writes.
        bool html = page->window->document->kind != DomDocumentKind_Xml;
        HtmlParserScript outer{};
        if (html) {
            page->parser.paused = false;
            outer = htmlParserBeginScript(&page->parser);
        }
        PrStatus status = stopIfDiscarded(page, executeScript(page, script));
        if (html)
            htmlParserEndScript(&page->parser, outer);
        page->parsing = false;
        releaseScript(script);
        // A script's failure stops the parse, as does the end of the document's browsing context. The XML parser has no
        // status of its own to carry it.
        if (status == PrStatus_Lost || (status != PrStatus_Ok && page->window->document->kind == DomDocumentKind_Xml)) {
            endStream(page, status);
        } else {
            if (status != PrStatus_Ok)
                page->parser.status = status;
            // What the script wrote may have met another script that pauses the parse.
            if (page->blocking == nullptr)
                resumeParse(page);
        }
    }
    for (uint32_t i = 0; i < page->soon.count;) {
        PreparedScript* ready = page->soon.data[i];
        if (!ready->ready) {
            ++i;
            continue;
        }
        page->soon.erase(i);
        executeScript(page, ready);
        releaseScript(ready);
        // A document whose browsing context a script ended runs no more of its scripts.
        if (page->discarded)
            return;
    }
    while (page->inOrder.count != 0 && page->inOrder.data[0]->ready) {
        PreparedScript* ready = page->inOrder.data[0];
        page->inOrder.erase(0);
        executeScript(page, ready);
        releaseScript(ready);
        if (page->discarded)
            return;
    }
    continueEnd(page);
}

void advanceTask(void* data) {
    PrHtmlPage* page = static_cast<PrHtmlPage*>(data);
    page->advanceQueued = false;
    advance(page);
}

// Queues a task that runs what has become ready, if a blocking script, a script to run as soon as possible or in order,
// or the end of the load waits.
void queueAdvance(PrHtmlPage* page) {
    bool waiting = page->blocking != nullptr || page->ending || page->soon.count != 0 || page->inOrder.count != 0;
    if (page->advanceQueued || !waiting)
        return;
    page->advanceQueued = true;
    htmlWindowQueueTask(page->window, advanceTask, page,
        [](void* data) { static_cast<PrHtmlPage*>(data)->advanceQueued = false; });
}

// The document host's notice that the style sheets that block scripts changed. A script that waits for them may now
// run.
void sheetsChanged(void* PR_NULLABLE context) {
    queueAdvance(static_cast<PrHtmlPage*>(context));
}

// Returns true if the agent's event loop runs the browsing context's tasks, which are its window's tasks. No tasks run
// while a load is on the stack, except from its settle hook.
bool runsTasks(const PrHtmlPage* page) {
    return !page->loading || page->settling;
}

double windowTaskDelay(void* global) {
    PrHtmlPage* page = static_cast<PrHtmlPage*>(global);
    return runsTasks(page) ? htmlWindowNextTaskDelay(page->window) : -1;
}

uint64_t windowFirstQueued(void* global) {
    PrHtmlPage* page = static_cast<PrHtmlPage*>(global);
    return runsTasks(page) ? htmlWindowFirstTaskOrder(page->window) : kDomTaskOrderNone;
}

// The settle hook spins the event loop, from the task that ends a streamed load too.
bool windowRunTask(void* global) {
    PrHtmlPage* page = static_cast<PrHtmlPage*>(global);
    if (page->settling)
        return htmlWindowSpinTask(page->window);
    return runsTasks(page) && htmlWindowRunTask(page->window);
}

// A window is not idle while it waits for a fetch, whose response arrives as a task.
bool windowIsIdle(void* global) {
    PrHtmlPage* page = static_cast<PrHtmlPage*>(global);
    return page->fetches == nullptr && htmlWindowIsIdle(page->window);
}

constexpr DomGlobalTasks kWindowTasks = {
    .delay = windowTaskDelay,
    .firstQueued = windowFirstQueued,
    .run = windowRunTask,
    .idle = windowIsIdle,
};

// The start of a serialized javascript: URL.
constexpr PrStringView kJavascriptScheme = "javascript:";

// Returns true if `url`, which is serialized, has the javascript scheme.
bool hasJavascriptScheme(PrStringView url) {
    return url.size >= kJavascriptScheme.size && PrStringView{url.data, kJavascriptScheme.size} == kJavascriptScheme;
}

// Returns true if `window`'s browsing context has the target name `name`.
bool hasTargetName(const PrHtmlWindow* window, PrStringView name) {
    const PrHtmlPage* page = htmlDocumentPage(window->document);
    return page != nullptr && prRawStringView(&page->targetName) == name;
}

// Returns the first window of the tree of `root`, in tree order, whose browsing context has the target name `name` and
// with which `current`'s is familiar, or with any if `familiar` is false.
PrHtmlWindow* PR_NULLABLE findInTree(const PrHtmlWindow* current, PrHtmlWindow* root, PrStringView name, bool familiar) {
    if (hasTargetName(root, name) && (!familiar || htmlBrowsingContextIsFamiliar(current, root)))
        return root;
    for (uint32_t i = 0; i < root->frames.count; ++i) {
        PrHtmlWindow* found = findInTree(current, root->frames.data[i].window, name, familiar);
        if (found != nullptr)
            return found;
    }
    return nullptr;
}

// Returns the window of the navigable that `name` names for `current` (html/#find-a-navigable-by-target-name): in the
// tree of `current`, then in the tree of its top-level traversable, then in the trees of the other top-level contexts
// of its group, in the order that they joined it, among the contexts with which `current`'s is familiar.
PrHtmlWindow* PR_NULLABLE findByName(PrHtmlWindow* current, PrStringView name) {
    PrHtmlWindow* top = current;
    while (top->parent != nullptr)
        top = top->parent;
    if (PrHtmlWindow* found = findInTree(current, current, name, false))
        return found;
    if (PrHtmlWindow* found = findInTree(current, top, name, false))
        return found;
    const HtmlBrowsingContextGroup* group = top->context->group;
    for (uint32_t i = 0; group != nullptr && i < group->contexts.count; ++i) {
        const HtmlBrowsingContext* context = group->contexts.data[i];
        if (context == top->context || context->page == nullptr)
            continue;
        if (PrHtmlWindow* found = findInTree(current, context->page->window, name, true))
            return found;
    }
    return nullptr;
}

// A feature of window.open()'s features argument: its name, normalized, and its value, both lowercase.
struct WindowFeature {
    PrRawString name;
    PrRawString value;
};

bool isFeatureSeparator(char c) {
    return prAsciiIsSpace(c) || c == '=' || c == ',';
}

// Returns `text` in ASCII lowercase.
PrRawString lowered(PrStringView text) {
    PrTextBuffer buffer{};
    prTextBufferAppend(&buffer, text);
    prTextBufferAsciiLower(&buffer);
    return prTextBufferTake(&buffer);
}

// Returns the name that a feature's name stands for (html/#normalizing-the-feature-name).
PrStringView normalizedFeatureName(PrStringView name) {
    if (name == "screenx")
        return "left";
    if (name == "screeny")
        return "top";
    if (name == "innerwidth")
        return "width";
    if (name == "innerheight")
        return "height";
    return name;
}

// Tokenizes the features argument of window.open() (html/#concept-window-open-features-tokenize) into `out`. A name
// that repeats takes the value of its last appearance.
void tokenizeFeatures(PrStringView features, RawArray<WindowFeature>* out) {
    size_t at = 0;
    while (at < features.size) {
        while (at < features.size && isFeatureSeparator(features.data[at]))
            ++at;
        size_t start = at;
        while (at < features.size && !isFeatureSeparator(features.data[at]))
            ++at;
        PrRawString collected = lowered(PrStringView{features.data + start, at - start});
        PrRawString name = prRawStringCopy(normalizedFeatureName(prRawStringView(&collected)));
        prRawStringReset(&collected);
        while (at < features.size && features.data[at] != '=') {
            if (features.data[at] == ',' || !isFeatureSeparator(features.data[at]))
                break;
            ++at;
        }
        PrStringView value = "";
        if (at < features.size && isFeatureSeparator(features.data[at])) {
            while (at < features.size && isFeatureSeparator(features.data[at]) && features.data[at] != ',')
                ++at;
            size_t valueStart = at;
            while (at < features.size && !isFeatureSeparator(features.data[at]))
                ++at;
            value = PrStringView{features.data + valueStart, at - valueStart};
        }
        if (prRawStringView(&name).size == 0) {
            prRawStringReset(&name);
            continue;
        }
        uint32_t existing = 0;
        while (existing < out->count && prRawStringView(&out->data[existing].name) != prRawStringView(&name))
            ++existing;
        if (existing < out->count) {
            prRawStringReset(&name);
            prRawStringReset(&out->data[existing].value);
            out->data[existing].value = lowered(value);
        } else {
            out->push(WindowFeature{name, lowered(value)});
        }
    }
}

void resetFeatures(RawArray<WindowFeature>* features) {
    for (WindowFeature& feature : *features) {
        prRawStringReset(&feature.name);
        prRawStringReset(&feature.value);
    }
    features->reset();
}

// Returns the value of the boolean feature `name` (html/#concept-window-open-features-parse-boolean), or `fallback` if
// the features have none: true for an empty value, "yes" or "true", and otherwise for a value that parses as an integer
// other than zero (html/#rules-for-parsing-integers).
bool featureIsSet(const RawArray<WindowFeature>& features, PrStringView name, bool fallback) {
    for (const WindowFeature& feature : features) {
        if (prRawStringView(&feature.name) != name)
            continue;
        PrStringView value = prRawStringView(&feature.value);
        if (value.size == 0 || value == "yes" || value == "true")
            return true;
        size_t at = 0;
        while (at < value.size && prAsciiIsSpace(value.data[at]))
            ++at;
        if (at < value.size && (value.data[at] == '-' || value.data[at] == '+'))
            ++at;
        bool nonzero = false;
        for (; at < value.size && prAsciiIsDigit(value.data[at]); ++at)
            nonzero = nonzero || value.data[at] != '0';
        return nonzero;
    }
    return fallback;
}

// Returns true if the features ask for a popup (html/#popup-window-is-requested).
bool popupRequested(const RawArray<WindowFeature>& features) {
    if (features.count == 0)
        return false;
    for (const WindowFeature& feature : features) {
        if (prRawStringView(&feature.name) == "popup")
            return featureIsSet(features, "popup", false);
    }
    if (!featureIsSet(features, "location", false) && !featureIsSet(features, "toolbar", false))
        return true;
    return !featureIsSet(features, "menubar", false) || !featureIsSet(features, "resizable", true) ||
        !featureIsSet(features, "scrollbars", false) || !featureIsSet(features, "status", false);
}

// Closes the page from the task that close() queued (html/#close-a-top-level-traversable): its documents are asked
// whether to unload, and unload, and then the host closes it (html/#definitely-close-a-top-level-traversable).
void closePageTask(void* data) {
    PrHtmlPage* page = static_cast<PrHtmlPage*>(data);
    fireBeforeUnload(page);
    unloadDocumentAndDescendants(page);
    page->host.closeWindow(page->host.context, page);
}

// A navigation that a task hands to the host.
struct Navigation {
    PrHtmlPage* page;
    uint32_t id;
    PrRawString url;
    PrRawString origin;         // the origin of the document that started the navigation (HtmlDocumentLoad::origin)
    HtmlHistoryCommit commit;   // how the document that the navigation loads takes its entry
    uint32_t step;              // the step of the entry that a traversal takes
    bool javascript;            // true if the URL's scheme is javascript
    PrRawString referrer;       // the URL of the document that started the navigation, or the null string
    PrFetchReferrerPolicy referrerPolicy;
    PrFetchEmbedderPolicy embedderPolicy; // the embedder policy of the document that started the navigation
    PrHtmlWindow* PR_NULLABLE source;     // the window that started the navigation, held, or null for a traversal
    bool sameOrigin;                      // true if the document that started the navigation shares the origin of the
                                          // page
    HtmlPostResource* PR_NULLABLE post;   // what the request sends with POST, or null for GET
};

void dropNavigation(void* data) {
    Navigation* navigation = static_cast<Navigation*>(data);
    htmlPostResourceDestroy(navigation->post);
    prRawStringReset(&navigation->url);
    prRawStringReset(&navigation->origin);
    prRawStringReset(&navigation->referrer);
    domEventTargetRelease(navigation->source);
    prMemoryFree(navigation);
}

void abortDocument(PrHtmlPage* page);
PrStatus startNavigation(PrHtmlPage* page, PrStringView url, PrStringView origin);

// Stops waiting for the page's document load. Its pieces in flight find no page, and its fetch is cancelled on the loop
// if it still runs.
void dropDocumentLoad(PrHtmlPage* page);

// Runs a javascript: URL in the page's document (html/#navigate-to-a-javascript:-url). A string that the script
// completes with becomes the markup of a new document at the same URL, which replaces the current entry. Any other
// completion leaves the document in place. A navigation that the script starts takes precedence over the string.
void runJavascriptUrl(PrHtmlPage* page, const Navigation* navigation) {
    dropDocumentLoad(page);
    bool insertion = navigation->id == page->insertionNavigation;
    page->insertionNavigation = 0;
    if (!navigation->sameOrigin || page->host.evaluate == nullptr)
        return;
    PrStringView url = prRawStringView(&navigation->url);
    PrStringView encoded = {url.data + kJavascriptScheme.size, url.size - kJavascriptScheme.size};
    PrTextBuffer decoded{};
    prTextBufferReserve(&decoded, encoded.size);
    decoded.size = uint32_t(prUrlPercentDecode(encoded, decoded.data, encoded.size));
    PrCharsetDecoder decoder = prCharsetDecoderMake(PrCharset_Utf8, 0);
    PrRawString text = {};
    PrStringView source = prCharsetDecodeView(&decoder, prTextBufferView(&decoded), PrCharsetInput_Final, &text);
    PrRawString result = {};
    bool isDocument = page->host.evaluate(page->host.context, page, source, &result);
    prRawStringReset(&text);
    prTextBufferReset(&decoded);
    if (isDocument && page->pendingNavigation == 0 && htmlWindowIsFullyActive(page->window) && !page->loading) {
        PrRawString documentUrl = prDomDocumentUrl(page->window->document);
        PrHtmlResponseHeaders headers{.contentType = "text/html;charset=utf-8"};
        abortDocument(page);
        page->nextCommit = HtmlHistoryCommit_Replace;
        page->initialBlank = false;
        // html/#evaluate-a-javascript:-url: the document has the active document's opener policy, which switches
        // nothing.
        page->openerPolicyResult = HtmlOpenerPolicyResult{.policy = page->window->openerPolicy};
        page->hasOpenerPolicyResult = true;
        htmlPageLoad(page, prRawStringView(&result), prRawStringView(&documentUrl), &headers);
        prRawStringReset(&documentUrl);
    } else if (insertion && page->initialBlank) {
        // A script that leaves the initial about:blank of an inserted iframe in place ends with the iframe's load event
        // (html/#navigate-to-a-javascript:-url).
        if (PrDomElement* container = htmlFrameContainer(page->window->document))
            domEventFire(container, "load", domDocumentNow(container->document));
    }
    prRawStringReset(&result);
}

// Navigates the page to another document (html/#navigate), from the task that htmlPageNavigate queued. A document that
// is still loading stops (html/#abort-a-document).
void runNavigation(void* data) {
    Navigation* navigation = static_cast<Navigation*>(data);
    PrHtmlPage* page = navigation->page;
    if (page->pendingNavigation == navigation->id) {
        page->pendingNavigation = 0;
        if (navigation->javascript) {
            runJavascriptUrl(page, navigation);
        } else {
            abortDocument(page);
            page->nextCommit = navigation->commit;
            page->nextStep = navigation->step;
            page->initiatorEmbedderPolicy = navigation->embedderPolicy;
            domEventTargetRelease(page->initiator);
            page->initiator = navigation->source;
            navigation->source = nullptr;
            prRawStringReset(&page->nextReferrer);
            page->nextReferrer = navigation->referrer;
            page->nextReferrerPolicy = navigation->referrerPolicy;
            navigation->referrer = prRawStringNull();
            htmlPostResourceDestroy(page->nextPost);
            page->nextPost = navigation->post;
            navigation->post = nullptr;
            startNavigation(page, prRawStringView(&navigation->url), prRawStringView(&navigation->origin));
        }
    }
    dropNavigation(navigation);
}

void resetResponses(RawArray<HtmlNavigationResponse>* responses) {
    for (HtmlNavigationResponse& response : *responses) {
        prRawStringReset(&response.url);
        prRawStringReset(&response.openerPolicy);
        prRawStringReset(&response.embedderPolicy);
        prRawStringReset(&response.resourcePolicy);
    }
    responses->reset();
}

void freePiece(HtmlDocumentLoadPiece* piece) {
    resetResponses(&piece->responses);
    prRawStringReset(&piece->url);
    prRawStringReset(&piece->contentType);
    prRawStringReset(&piece->contentLanguage);
    prRawStringReset(&piece->contentEncoding);
    prRawStringReset(&piece->serverTiming);
    prRawStringReset(&piece->referrerPolicy);
    prRawStringReset(&piece->sentReferrer);
    prTextBufferReset(&piece->bytes);
    prMemoryFree(piece);
}

void releaseDocumentLoad(HtmlDocumentLoad* load) {
    if (load->references.fetchSub(1) != 1)
        return;
    if (load->head != nullptr)
        freePiece(load->head);
    resetResponses(&load->redirects);
    prRawStringReset(&load->url);
    prRawStringReset(&load->origin);
    prRawStringReset(&load->contentType);
    prRawStringReset(&load->contentEncoding);
    prRawStringReset(&load->serverTiming);
    prRawStringReset(&load->referrer);
    prRawStringReset(&load->sentReferrer);
    htmlPostResourceDestroy(load->post);
    prMutexReset(&load->lock);
    prMemoryFree(load);
}

// Returns why a navigation's fetch failed, as a sentence for the page that says so.
PrStringView failureReason(PrNetError error) {
    switch (error) {
        case PrNetError_None: return "The address is not one that can be fetched.";
        case PrNetError_NameNotResolved: return "The server's name was not found.";
        case PrNetError_Refused: return "The server refused the connection.";
        case PrNetError_Unreachable: return "The server cannot be reached.";
        case PrNetError_TimedOut: return "The connection timed out.";
        case PrNetError_Reset: return "The connection was reset.";
        case PrNetError_Protocol: return "The server's response was not accepted: its certificate, its TLS or its HTTP.";
        case PrNetError_Blocked: return "A policy blocked the request.";
        default: return "The network failed.";
    }
}

// Appends `text` to `out` with the characters that HTML reads as markup escaped.
void appendEscaped(PrTextBuffer* out, PrStringView text) {
    for (size_t i = 0; i < text.size; ++i) {
        char c = text.data[i];
        if (c == '<')
            prTextBufferAppend(out, "&lt;");
        else if (c == '>')
            prTextBufferAppend(out, "&gt;");
        else if (c == '&')
            prTextBufferAppend(out, "&amp;");
        else
            prTextBufferAppendChar(out, c);
    }
}

// Loads a document at `url` that says why the navigation to it failed, as a browser's error page does, and reports the
// failure at the end of its load.
void loadFailure(PrHtmlPage* page, PrStringView url, PrNetError error) {
    PrTextBuffer html{};
    prTextBufferAppend(&html, "<!doctype html><title>Not loaded</title><body style=\"font: 16px system-ui; margin: 40px\">"
        "<h1>The page did not load</h1><p>");
    appendEscaped(&html, url);
    prTextBufferAppend(&html, "</p><p>");
    appendEscaped(&html, failureReason(error));
    prTextBufferAppend(&html, "</p>");
    PrHtmlResponseHeaders headers{.contentType = "text/html;charset=utf-8"};
    page->navigationFailure = PrStatus_Io;
    htmlPageLoad(page, prTextBufferView(&html), url, &headers);
    page->navigationFailure = PrStatus_Ok;
    prTextBufferReset(&html);
}

// Ends the load's part on the agent, once its fetch has ended or failed.
void endDocumentLoad(PrHtmlPage* page) {
    HtmlDocumentLoad* load = page->documentLoad;
    page->documentLoad = nullptr;
    load->page = nullptr;
    releaseDocumentLoad(load);
}

// Begins the document of the response whose head is `head`, as its computed type `type` says. A type that is handed off
// leaves the navigable's document (html/#navigate-non-Document). Returns false if the load ends here.
bool beginResponse(PrHtmlPage* page, const HtmlDocumentLoadPiece* head, PrStringView type) {
    if (loadKindOf(type) == HtmlLoadKind_HandOff) {
        dropDocumentLoad(page);
        return false;
    }
    // A frame's container's embedder policy refuses each response that the cross-origin resource policy check refuses,
    // and a final response whose document's embedder policy does not adhere to it
    // (html/#check-a-navigation-response's-adherence-to-its-embedder-policy).
    if (PrHtmlWindow* parent = page->window->parent) {
        PrRawString origin = htmlWindowOrigin(parent);
        bool allowed = true;
        for (const HtmlNavigationResponse& response : head->responses)
            allowed = allowed && nestedResponseAllowed(prRawStringView(&origin), parent->embedderPolicy, response);
        prRawStringReset(&origin);
        if (allowed && prFetchEmbedderPolicyIsolates(parent->embedderPolicy) && head->responses.count != 0) {
            PrFetchEmbedderPolicy policy = responseEmbedderPolicy(head->responses.last(),
                page->initiatorEmbedderPolicy, parent->embedderPolicy, parent->secureContext);
            allowed = prFetchEmbedderPolicyIsolates(policy);
        }
        if (!allowed) {
            PrRawString url = prRawStringCopy(prRawStringView(&page->documentLoad->url));
            dropDocumentLoad(page);
            loadFailure(page, prRawStringView(&url), PrNetError_Blocked);
            prRawStringReset(&url);
            return false;
        }
    }
    if (page->window->parent == nullptr) {
        page->openerPolicyResult = enforceOpenerPolicies(page, head->responses);
        page->hasOpenerPolicyResult = true;
        // A sandboxed top-level context loads no document that sets an opener policy (html/#process-a-navigate-fetch).
        if (page->openerPolicyResult.policy != HtmlOpenerPolicy_UnsafeNone && page->window->sandbox != 0) {
            page->hasOpenerPolicyResult = false;
            PrRawString url = prRawStringCopy(prRawStringView(&page->documentLoad->url));
            dropDocumentLoad(page);
            loadFailure(page, prRawStringView(&url), PrNetError_Blocked);
            prRawStringReset(&url);
            return false;
        }
    }
    PrHtmlResponseHeaders headers{
        .contentType = type,
        .contentLanguage = prRawStringView(&head->contentLanguage),
        .referrerPolicy = prRawStringView(&head->referrerPolicy),
        .crossOriginEmbedderPolicy =
            head->responses.count != 0 ? prRawStringView(&head->responses.last().embedderPolicy) : PrStringView{},
    };
    if (htmlPageBeginStreamedLoad(page, prRawStringView(&head->url), &headers) == PrStatus_Ok)
        return true;
    page->hasOpenerPolicyResult = false;
    PrRawString url = prRawStringCopy(prRawStringView(&page->documentLoad->url));
    dropDocumentLoad(page);
    loadFailure(page, prRawStringView(&url), PrNetError_None);
    prRawStringReset(&url);
    return false;
}

// Returns what the head of a document's response says of its type.
PrMimeSniffResource resourceOf(const HtmlDocumentLoadPiece* head) {
    return PrMimeSniffResource{.supplied = prRawStringView(&head->contentType), .flags = head->sniffFlags};
}

// Begins the document of a load whose head is waiting for sniffing, once the bytes received so far determine the type
// or the body is `complete`. Then appends those bytes to the load. Returns false if the load ends here.
bool beginSniffed(PrHtmlPage* page, HtmlDocumentLoad* load, bool complete) {
    HtmlDocumentLoadPiece* head = load->head;
    PrStringView bytes = prTextBufferView(&head->bytes);
    PrMimeSniffResource resource = resourceOf(head);
    if (prMimeSniffNeedsHeader(&resource) && !complete && bytes.size < kPrMimeSniffMaxHeaderBytes)
        return true;
    PrStringView type = prMimeSniffComputedType(&resource, prStringBytes(bytes));
    load->head = nullptr;
    bool begun = beginResponse(page, head, type);
    if (begun && bytes.size != 0)
        prHtmlPageAppendLoad(page, bytes);
    freePiece(head);
    return begun;
}

// Loads a piece that the loop posted, in a task of the agent, unless the page dropped the load.
void receivePiece(void* PR_NULLABLE data) {
    HtmlDocumentLoadPiece* piece = static_cast<HtmlDocumentLoadPiece*>(data);
    HtmlDocumentLoad* load = piece->load;
    PrHtmlPage* page = load->page;
    if (page != nullptr) {
        switch (piece->kind) {
            case HtmlLoadPiece_Head: {
                load->responded = true;
                load->timing = piece->timing;
                prRawStringReset(&load->contentType);
                load->contentType = prRawStringCopy(prRawStringView(&piece->contentType));
                prRawStringReset(&load->contentEncoding);
                load->contentEncoding = prRawStringCopy(prRawStringView(&piece->contentEncoding));
                prRawStringReset(&load->serverTiming);
                load->serverTiming = prRawStringCopy(prRawStringView(&piece->serverTiming));
                load->responseStatus = piece->responseStatus;
                prRawStringReset(&load->sentReferrer);
                load->sentReferrer = prRawStringClone(&piece->sentReferrer);
                // A type that depends on the body waits for its resource header (mimesniff/#read-the-resource-header).
                PrMimeSniffResource resource = resourceOf(piece);
                if (!prMimeSniffNeedsHeader(&resource)) {
                    beginResponse(page, piece, resource.supplied);
                } else {
                    load->head = piece;
                    piece = nullptr;
                }
                break;
            }
            case HtmlLoadPiece_Body:
                if (load->head == nullptr) {
                    prHtmlPageAppendLoad(page, prTextBufferView(&piece->bytes));
                    break;
                }
                prTextBufferAppend(&load->head->bytes, prTextBufferView(&piece->bytes));
                beginSniffed(page, load, false);
                break;
            case HtmlLoadPiece_End: {
                if (load->head != nullptr && !beginSniffed(page, load, true))
                    break;
                load->timing = piece->timing;
                HtmlResourceReport report{};
                if (documentFetchReport(page, &report))
                    htmlPerformanceEndNavigationFetch(page->window, &report);
                endDocumentLoad(page);
                prHtmlPageEndLoad(page);
                break;
            }
            case HtmlLoadPiece_Fail: {
                PrRawString url = prRawStringCopy(prRawStringView(&load->url));
                endDocumentLoad(page);
                loadFailure(page, prRawStringView(&url), piece->error);
                prRawStringReset(&url);
                break;
            }
        }
    }
    releaseDocumentLoad(load);
    if (piece != nullptr)
        freePiece(piece);
}

// Posts a piece to the agent, on the loop, unless the page dropped the load.
void postPiece(HtmlDocumentLoad* load, HtmlDocumentLoadPiece* piece) {
    piece->load = load;
    prMutexLock(&load->lock);
    bool dropped = load->dropped;
    if (!dropped) {
        load->references.fetchAdd(1);
        prDomAgentPost(load->agent, receivePiece, piece);
    }
    prMutexUnlock(&load->lock);
    if (dropped)
        freePiece(piece);
}

// Ends the fetch on the loop, once, and releases the loop's reference.
void endLoadOnLoop(HtmlDocumentLoad* load) {
    load->loopDone = true;
    prFetchDestroy(load->fetch);
    load->fetch = nullptr;
    releaseDocumentLoad(load);
}

HtmlDocumentLoadPiece* newPiece(HtmlLoadPiece kind) {
    HtmlDocumentLoadPiece* piece = allocZeroed<HtmlDocumentLoadPiece>();
    piece->kind = kind;
    return piece;
}

// Posts what the fetch's body has, on the loop.
void postBody(HtmlDocumentLoad* load, PrFetch* fetch) {
    HtmlDocumentLoadPiece* piece = newPiece(HtmlLoadPiece_Body);
    char chunk[16 * 1024];
    for (size_t got = prFetchRead(fetch, reinterpret_cast<uint8_t*>(chunk), sizeof(chunk)); got != 0;
            got = prFetchRead(fetch, reinterpret_cast<uint8_t*>(chunk), sizeof(chunk)))
        prTextBufferAppend(&piece->bytes, PrStringView{chunk, uint32_t(got)});
    if (piece->bytes.size != 0)
        postPiece(load, piece);
    else
        freePiece(piece);
}

// Receives the document fetch's events on the loop.
void documentLoadEvent(void* PR_NULLABLE context, PrFetch* fetch, PrFetchEvent event) {
    HtmlDocumentLoad* load = static_cast<HtmlDocumentLoad*>(context);
    switch (event) {
        case PrFetchEvent_Response: {
            HtmlDocumentLoadPiece* piece = newPiece(HtmlLoadPiece_Head);
            // The document's URL keeps the fragment that the navigation asked for, which the response's URL has not.
            PrTextBuffer url{};
            prTextBufferAppend(&url, prFetchUrl(fetch));
            PrStringView asked = prRawStringView(&load->url);
            for (size_t i = 0; i < asked.size; ++i) {
                if (asked.data[i] == '#') {
                    prTextBufferAppend(&url, PrStringView{asked.data + i, asked.size - i});
                    break;
                }
            }
            piece->url = prRawStringCopy(prTextBufferView(&url));
            prTextBufferReset(&url);
            ResponseMime mime = responseMimeOf(fetch);
            piece->contentType = mime.type;
            piece->sniffFlags = mime.sniffFlags;
            piece->contentLanguage = prFetchHeaderCombined(fetch, "content-language");
            piece->contentEncoding = prFetchHeaderCombined(fetch, "content-encoding");
            piece->serverTiming = prFetchHeaderCombined(fetch, "server-timing");
            piece->referrerPolicy = prFetchHeaderCombined(fetch, "referrer-policy");
            piece->responses = load->redirects;
            load->redirects = RawArray<HtmlNavigationResponse>{};
            piece->responses.push(navigationResponseOf(fetch));
            if (prFetchSentReferrer(fetch).data != nullptr)
                piece->sentReferrer = prRawStringCopy(prFetchSentReferrer(fetch));
            piece->responseStatus = prFetchStatus(fetch);
            piece->timing = prFetchTiming(fetch);
            postPiece(load, piece);
            break;
        }
        case PrFetchEvent_Readable:
            postBody(load, fetch);
            break;
        case PrFetchEvent_End: {
            postBody(load, fetch);
            HtmlDocumentLoadPiece* piece = newPiece(HtmlLoadPiece_End);
            piece->timing = prFetchTiming(fetch);
            postPiece(load, piece);
            endLoadOnLoop(load);
            break;
        }
        case PrFetchEvent_Fail: {
            HtmlDocumentLoadPiece* piece = newPiece(HtmlLoadPiece_Fail);
            piece->error = prFetchError(fetch);
            postPiece(load, piece);
            endLoadOnLoop(load);
            break;
        }
        case PrFetchEvent_Redirect:
            load->redirects.push(navigationResponseOf(fetch));
            break;
    }
}

// Starts the document's fetch on the loop, as a navigation that the user starts: with no client, so from an opaque
// origin and with no referrer. A load that the page dropped first is left to its cancel task.
void beginLoadOnLoop(void* PR_NULLABLE data) {
    HtmlDocumentLoad* load = static_cast<HtmlDocumentLoad*>(data);
    prMutexLock(&load->lock);
    bool dropped = load->dropped;
    prMutexUnlock(&load->lock);
    if (dropped)
        return;
    PrFetchRequestDesc desc{
        .url = prRawStringView(&load->url),
        .destination = load->destination,
        .mode = PrFetchMode_Navigate,
        .credentials = PrFetchCredentials_Include,
        .origin = prRawStringView(&load->origin),
        .referrer = prRawStringView(&load->referrer),
        .referrerPolicy = load->referrerPolicy,
    };
    PrFetchHeader contentType{};
    if (const HtmlPostResource* post = load->post) {
        contentType = PrFetchHeader{"Content-Type", prRawStringView(&post->contentType)};
        desc.method = "POST";
        desc.headers = &contentType;
        desc.headerCount = 1;
        desc.body = prStringBytes(prRawStringView(&post->body));
    }
    if (prFetchCreate(load->fetcher, &desc, documentLoadEvent, load, &load->fetch) != PrStatus_Ok) {
        postPiece(load, newPiece(HtmlLoadPiece_Fail));
        endLoadOnLoop(load);
    }
}

// Cancels a dropped load on the loop if its fetch still runs, and releases the reference that the cancel holds.
void cancelLoadOnLoop(void* PR_NULLABLE data) {
    HtmlDocumentLoad* load = static_cast<HtmlDocumentLoad*>(data);
    if (!load->loopDone)
        endLoadOnLoop(load);
    releaseDocumentLoad(load);
}

void dropDocumentLoad(PrHtmlPage* page) {
    HtmlDocumentLoad* load = page->documentLoad;
    if (load == nullptr)
        return;
    page->documentLoad = nullptr;
    load->page = nullptr;
    prMutexLock(&load->lock);
    load->dropped = true;
    prMutexUnlock(&load->lock);
    // The cancel takes the page's reference.
    prNetPost(prFetchNetworkNet(load->fetcher), cancelLoadOnLoop, load);
}

// Cancels the fetch of an iframe's source that its container's document runs, which would otherwise replace the
// browsing context. The document that replaces the initial about:blank then fires load at the iframe.
void cancelFrameSource(PrHtmlPage* page) {
    // A navigation of an iframe that waits to load lazily ends its wait (html/#navigate).
    PrDomElement* lazy = htmlFrameContainer(page->window->document);
    PrHtmlPage* lazyHolder = lazy != nullptr ? htmlDocumentPage(lazy->document) : nullptr;
    if (lazyHolder != nullptr) {
        PrRawString waited = stopLazyLoad(lazyHolder, lazy);
        prRawStringReset(&waited);
    }
    if (!page->awaitingSource)
        return;
    page->awaitingSource = false;
    page->initialBlank = false;
    PrDomElement* container = htmlFrameContainer(page->window->document);
    if (container == nullptr)
        return;
    ++domElementState(container)->generation;
    // The cancelled fetch no longer delays the load event of the container's document.
    PrHtmlPage* holder = htmlDocumentPage(container->document);
    if (holder == nullptr)
        return;
    for (HtmlFetch* fetch = holder->fetches; fetch != nullptr; fetch = fetch->next) {
        if (fetch->answered || fetch->done != frameFetched || static_cast<EmbedFetch*>(fetch->data)->element != container)
            continue;
        dropFetch(fetch);
        queueAdvance(holder);
        return;
    }
}

// html/#nav-stop: the navigable's ongoing navigation is cancelled, and its document stops loading what it waits for
// (html/#abort-a-document).
void stopLoading(PrHtmlPage* page) {
    page->pendingNavigation = 0;
    cancelFrameSource(page);
    dropDocumentLoad(page);
    dropFetches(page);
}

// html/#abort-a-document: a load whose input is still arriving, or whose parse waits for a script, stops.
void abortDocument(PrHtmlPage* page) {
    if (!page->window->streaming)
        return;
    htmlParserReset(&page->parser);
    page->window->streaming = false;
    page->streamPdf = false;
    prTextBufferReset(&page->streamInput);
    page->streamRead = 0;
    releaseWaiting(page);
}

// Fires visibilitychange at the window's document in a task of the window (html/#update-the-visibility-state). The
// event bubbles, and the task holds the document.
void queueVisibilityChange(PrHtmlWindow* window) {
    PrDomDocument* document = window->document;
    if (document == nullptr)
        return;
    auto fire = [](void* data) {
        PrDomDocument* held = static_cast<PrDomDocument*>(data);
        PrDomEventInit init = prDomEventInitDefault();
        init.bubbles = true;
        init.timeStamp = domDocumentNow(held);
        PrDomEvent* event = prDomEventCreate("visibilitychange", &init);
        event->trusted = true;
        domEventDispatch(held, event);
        domEventRelease(event);
        domNodeUnhold(held);
    };
    domNodeHold(document);
    htmlWindowQueueTask(window, fire, document, [](void* data) { domNodeUnhold(static_cast<PrDomDocument*>(data)); });
}

// Queues a task that fires languagechange at the window (html/#event-languagechange).
void queueLanguageChange(PrHtmlWindow* window) {
    auto fire = [](void* data) {
        PrHtmlWindow* held = static_cast<PrHtmlWindow*>(data);
        PrDomEventInit init = prDomEventInitDefault();
        init.timeStamp = htmlWindowClockNow(held);
        PrDomEvent* event = prDomEventCreate("languagechange", &init);
        event->trusted = true;
        domEventDispatch(held, event);
        domEventRelease(event);
        domEventTargetRelease(held);
    };
    domEventTargetRetain(window);
    htmlWindowQueueTask(window, fire, window, [](void* data) { domEventTargetRelease(static_cast<PrHtmlWindow*>(data)); });
}

bool documentFetchReport(PrHtmlPage* page, HtmlResourceReport* out) {
    HtmlDocumentLoad* load = page->documentLoad;
    if (load == nullptr) {
        PrHtmlWindow* parent = page->window->parent;
        PrHtmlPage* holder = parent != nullptr ? htmlDocumentPage(parent->document) : nullptr;
        const HtmlFetch* fetch = holder != nullptr ? holder->completingFetch : nullptr;
        if (fetch == nullptr || fetch->destination == DomFetchDestination_Document || !navigates(fetch->destination))
            return false;
        *out = reportOf(fetch);
        out->initiator = PrFetchInitiator_Navigation;
        out->responseType = PrFetchResponseType_Basic;
        return true;
    }
    *out = HtmlResourceReport{
        .url = prRawStringView(&load->url),
        .initiator = PrFetchInitiator_Navigation,
        .timing = load->timing,
        .requested = load->requested,
        .responseType = PrFetchResponseType_Basic,
        .responseStatus = load->responseStatus,
        .contentType = prRawStringView(&load->contentType),
        .contentEncoding = prRawStringView(&load->contentEncoding),
        .serverTiming = prRawStringView(&load->serverTiming),
        .sentReferrer = prRawStringView(&load->sentReferrer),
    };
    return true;
}

// Returns the destination of the fetches that navigate `page`: Document for a top-level page, and for the page of a
// frame, iframe, object or embed element, that element's destination (html/#create-navigation-params-by-fetching).
PrFetchDestination navigationDestinationOf(const PrHtmlPage* page) {
    const PrHtmlWindow* parent = page->window->parent;
    if (parent == nullptr)
        return PrFetchDestination_Document;
    for (const HtmlFrame& frame : parent->frames) {
        if (frame.window != page->window)
            continue;
        switch (frame.container->tag) {
            case PrDomTag_Frame: return PrFetchDestination_Frame;
            case PrDomTag_Object: return PrFetchDestination_Object;
            case PrDomTag_Embed: return PrFetchDestination_Embed;
            default: return PrFetchDestination_Iframe;
        }
    }
    return PrFetchDestination_Iframe;
}

// Navigates the page to the document at `url`, as prHtmlPageNavigate describes, with a fetch from `origin`: a
// document's serialized origin, or the null view for a navigation that the user started.
PrStatus startNavigation(PrHtmlPage* page, PrStringView url, PrStringView origin) {
    if (page->host.fetcher == nullptr || page->loading || page->runningScript || page->window->streaming)
        return PrStatus_InvalidState;
    PrUrl* parsed = nullptr;
    PrStatus status = prUrlCreate(url, nullptr, PrCharset_Utf8, &parsed);
    prUrlDestroy(parsed);
    if (status != PrStatus_Ok)
        return status;
    dropDocumentLoad(page);
    HtmlDocumentLoad* load = allocZeroed<HtmlDocumentLoad>();
    load->page = page;
    load->agent = page->window->agent;
    load->fetcher = page->host.fetcher;
    load->destination = navigationDestinationOf(page);
    load->url = prRawStringCopy(url);
    load->origin = prRawStringCopy(origin);
    load->requested = htmlWindowClockNow(page->window);
    load->referrer = page->nextReferrer;
    load->referrerPolicy = page->nextReferrerPolicy;
    load->post = page->nextPost;
    page->nextReferrer = prRawStringNull();
    page->nextReferrerPolicy = PrFetchReferrerPolicy_Default;
    page->nextPost = nullptr;
    prMutexInit(&load->lock);
    load->references.store(2);
    page->documentLoad = load;
    prNetPost(prFetchNetworkNet(load->fetcher), beginLoadOnLoop, load);
    return PrStatus_Ok;
}

// Gives each object and embed element of the document the natural dimensions of the SVG document that it shows
// (SVG2/coords.html#SizingSVGInCSS). An SVG document is one whose root is an svg element. Other content has no natural
// dimensions, and takes the default object size. The SVG document can change at any time, so its dimensions are read
// again before a layout that follows a change to it. The content's presentation hears of every change to the document,
// and holds it until its own update, which follows this one. The presentation hears of each element whose dimensions
// change.
void sizeEmbeddedSvgs(PrDomDocument* document) {
    PrHtmlWindow* window = static_cast<PrHtmlWindow*>(document->global);
    if (window == nullptr)
        return;
    for (uint32_t i = 0; i < window->frames.count; ++i) {
        HtmlFrame& frame = window->frames.data[i];
        PrDomElement* container = frame.container;
        if (!domIsHtml(container, PrDomTag_Object) && !domIsHtml(container, PrDomTag_Embed))
            continue;
        PrDomDocument* content = frame.window->document;
        PrHtmlPage* page = content != nullptr ? htmlDocumentPage(content) : nullptr;
        const PrCssPresentation* presented = page != nullptr ? page->presentation : nullptr;
        bool known = presented != nullptr && presented->document == content;
        if (known && !presented->changed && frame.sized == content && frame.sizedVersion == presented->version)
            continue;
        frame.sized = known ? content : nullptr;
        frame.sizedVersion = known ? presented->version : 0;
        PrDomElement* root = content != nullptr ? prDomDocumentElement(content) : nullptr;
        PrSvgElement* svg = nullptr;
        if (root != nullptr && root->space == PrDomNamespace_Svg && root->tag == PrDomTag_Svg)
            svg = prSvgElementQuery(prDomElementAsEventTarget(root));
        PrLayoutNaturalSize natural = svg != nullptr ? htmlSvgNaturalSize(svg) : prLayoutNaturalSizeNone();
        DomElementState* state = domElementState(container);
        PrLayoutNaturalSize& held = state->embedNatural;
        if (natural.width == held.width && natural.height == held.height && natural.ratio == held.ratio)
            continue;
        held = natural;
        cssPresentationElementContentChanged(container);
    }
}

// Returns the opener policy of the initial about:blank that `creator`'s document creates: its top-level document's, if
// it has the origin of that document (html/#creating-a-new-browsing-context).
HtmlOpenerPolicy inheritedOpenerPolicy(const PrHtmlWindow* creator) {
    const PrHtmlWindow* top = htmlTopWindow(creator);
    return htmlWindowIsSameOrigin(creator, top) ? top->openerPolicy : HtmlOpenerPolicy_UnsafeNone;
}

// Gives the page's new browsing context what `opening` asks of it (html/#creating-a-new-auxiliary-browsing-context):
// its name, its popup and sandbox flags, and, unless it opens without an opener, its opener. The opener's document
// gives the initial about:blank its origin, opener policy and secureness.
void applyOpening(PrHtmlPage* page, const PrHtmlWindowOpening* opening) {
    HtmlBrowsingContext* context = page->context;
    PrHtmlWindow* source = opening->source;
    context->popup = opening->popup;
    context->createdByWebContent = true;
    context->popupSandbox = opening->popupSandbox;
    page->window->sandbox = opening->popupSandbox;
    if (opening->permitsSource) {
        context->permittedNavigator = source->context;
        htmlBrowsingContextRetain(source->context);
    }
    page->targetName = prRawStringCopy(opening->name);
    if (opening->noopener)
        return;
    context->auxiliary = true;
    context->opener = source->context;
    htmlBrowsingContextRetain(source->context);
    page->window->creator = source;
    domEventTargetRetain(source);
    page->window->openerPolicy = inheritedOpenerPolicy(source);
    page->window->secureContext = source->secureContext;
    page->window->embedderPolicy = source->embedderPolicy;
    page->initiatorEmbedderPolicy = source->embedderPolicy;
}

// The Authorization that a request's URL credentials give it: Basic, of the URL's username and password. The fetcher
// sends it where the request includes credentials (PrFetchRequestDesc::authorization).
PrRawString urlAuthorization(const PrUrl* url) {
    // The URL keeps its username and password percent-encoded, and the header carries their bytes.
    PrTextBuffer pair = {};
    auto appendDecoded = [&](PrStringView encoded) {
        uint32_t at = pair.size;
        prTextBufferReserve(&pair, at + uint32_t(encoded.size));
        pair.size += uint32_t(prUrlPercentDecode(encoded, pair.data + at, encoded.size));
    };
    appendDecoded(prUrlUsername(url));
    prTextBufferAppendChar(&pair, ':');
    appendDecoded(prUrlPassword(url));
    PrStringView credentials = prTextBufferView(&pair);
    size_t size = prBase64EncodedSize(credentials.size);
    PrTextBuffer value = {};
    prTextBufferAppend(&value, "Basic ");
    prTextBufferReserve(&value, value.size + uint32_t(size));
    value.size += uint32_t(prBase64Encode(credentials, value.data + value.size, size));
    prTextBufferReset(&pair);
    return prTextBufferTake(&value);
}

} // namespace

PrStatus htmlDocumentOpen(PrDomDocument* document) {
    if (!takesDynamicMarkup(document))
        return PrStatus_InvalidState;
    // html/#document-open-steps: does nothing while the document unloads.
    if (document->unloadCounter != 0)
        return PrStatus_Ok;
    PrHtmlPage* page = htmlDocumentPage(document);
    // A document that no browsing context shows, as one that its browsing context left or one that script made, is
    // opened as any other, with a parser that runs no scripts.
    if (page == nullptr) {
        eraseListeners(document);
        // The window whose document this still is loses its listeners too.
        PrDomEventTarget* window = htmlDocumentFormerWindow(document);
        if (window != nullptr && static_cast<PrHtmlWindow*>(window)->document == document)
            domListenersErase(static_cast<PrHtmlWindow*>(window));
        domReplaceAll(document, nullptr);
        htmlDocumentParser(document, true);
        return PrStatus_Ok;
    }
    // html/#document-open-steps: does nothing while the parser runs a script or parses a load.
    if (page->runningScript || (page->parsing && !page->scriptCreated))
        return PrStatus_Ok;
    if (page->scriptCreated)
        htmlParserReset(&page->parser);
    // A page that is navigating stops loading.
    if (page->awaitingSource || page->pendingNavigation != 0)
        stopLoading(page);
    abortDocument(page);
    page->initialBlank = false;
    // The listeners of the document and the window are erased, and the document's children are removed. A
    // script-created parser takes over the document, with its insertion point at the end of an empty input.
    eraseListeners(document);
    domListenersErase(page->window);
    domReplaceAll(document, nullptr);
    startParser(page, document);
    htmlParserOpen(&page->parser);
    page->scriptCreated = true;
    // A script-created parser reads text, which no charset decodes.
    page->confidence = HtmlConfidence_Irrelevant;
    return PrStatus_Ok;
}

PrStatus htmlDocumentWrite(PrDomDocument* document, PrStringView text) {
    if (!takesDynamicMarkup(document))
        return PrStatus_InvalidState;
    PrHtmlPage* page = htmlDocumentPage(document);
    if (page == nullptr) {
        // A document that its browsing context replaced with another is no longer active, and takes no writes; a
        // document that never had a browsing context, or whose context is gone, takes them in a parser of its own.
        if (htmlDocumentReplaced(document))
            return PrStatus_Ok;
        // If the insertion point is undefined, the document is opened anew (html/#document-write-steps).
        HtmlParser* parser = htmlDocumentParser(document);
        if (parser == nullptr && document->unloadCounter != 0)
            return PrStatus_Ok;
        if (parser == nullptr) {
            htmlDocumentOpen(document);
            parser = htmlDocumentParser(document);
        }
        if (parser != nullptr)
            htmlParserAppend(parser, text);
        return PrStatus_Ok;
    }
    // html/#document-write-steps: a script that the parser runs writes at the insertion point, and the parse goes on to
    // that point before the call returns.
    if (page->runningScript) {
        htmlParserWrite(&page->parser, text);
        return PrStatus_Ok;
    }
    // If the insertion point is undefined, the document is opened anew, unless an external or module script is writing.
    if (!page->scriptCreated) {
        if (page->ignoreDestructiveWrites != 0 || document->unloadCounter != 0)
            return PrStatus_Ok;
        htmlDocumentOpen(document);
        if (!page->scriptCreated)
            return PrStatus_Ok;
    }
    return runScriptCreated(page, htmlParserAppend, text);
}

PrStatus htmlDocumentClose(PrDomDocument* document) {
    if (!takesDynamicMarkup(document))
        return PrStatus_InvalidState;
    PrHtmlPage* page = htmlDocumentPage(document);
    if (page == nullptr) {
        // The parse runs to the end of its input, which leaves the insertion point undefined.
        if (HtmlParser* parser = htmlDocumentParser(document)) {
            htmlParserClose(parser);
            htmlDocumentEndParser(document);
        }
        return PrStatus_Ok;
    }
    if (!page->scriptCreated)
        return PrStatus_Ok;
    // A script that the parser runs closes the input, and the parse ends when control returns to the parser.
    if (page->runningScript) {
        page->parser.tokenizer.open = false;
        return PrStatus_Ok;
    }
    return runScriptCreated(page, closeStep, PrStringView{});
}

void htmlPageFrames(PrHtmlPage* page, RawArray<PrHtmlPage*>* out) {
    // The window holds its frames in the order they were made, and each takes its place by its iframe's.
    const RawArray<HtmlFrame>& frames = page->window->frames;
    RawArray<const PrDomNode*> containers;
    uint32_t start = out->count;
    for (uint32_t i = 0; i < frames.count; ++i) {
        for (uint32_t k = 0; k < page->children.count; ++k) {
            PrHtmlPage* child = page->children.data[k];
            if (child->window != frames.data[i].window)
                continue;
            const PrDomNode* container = prDomElementAsNode(frames.data[i].container);
            uint32_t at = containers.count;
            containers.push(container);
            out->push(child);
            for (; at != 0 && domNodeShadowIncludingPrecedes(container, containers.data[at - 1]); --at) {
                containers.data[at] = containers.data[at - 1];
                out->data[start + at] = out->data[start + at - 1];
            }
            containers.data[at] = container;
            out->data[start + at] = child;
        }
    }
    containers.reset();
}

void htmlPageRenderEmbeds(PrHtmlPage* page) {
    for (uint32_t i = 0; i < page->unrenderedEmbeds.count;) {
        PrDomElement* element = page->unrenderedEmbeds.data[i];
        bool active = embedActive(page, element);
        if (active && !cssViewIsRendered(element)) {
            ++i;
            continue;
        }
        page->unrenderedEmbeds.erase(i);
        if (active)
            embedElementChanged(page, element);
        domNodeUnhold(element);
    }
}

PrHtmlPage* PR_NULLABLE htmlDocumentPage(const PrDomDocument* document) {
    const DomDocumentHost* host = document->host;
    if (host == nullptr || host->fetch != fetchHost)
        return nullptr;
    PrHtmlPage* page = static_cast<PrHtmlPage*>(host->context);
    return page->window->document == document ? page : nullptr;
}

PrVec2 htmlPageContainingExtent(const PrHtmlPage* page) {
    return page->printed ? page->print.firstArea : page->viewport;
}

PrVec2 htmlPageViewport(const PrHtmlPage* page) {
    return page->viewport;
}

void htmlPageSetViewportScrollbars(PrHtmlPage* page, bool shows) {
    if (page->window->media.viewportScrollbars == shows)
        return;
    page->window->media.viewportScrollbars = shows;
    cssPresentationDocumentMediaChanged(page->window->document);
}

void htmlFrameAttributeChanged(PrDomElement* element, PrStringView name) {
    if (name != "scrolling" && name != "width" && name != "height")
        return;
    PrHtmlWindow* window = htmlFrameWindow(element);
    PrHtmlPage* child = window != nullptr ? prHtmlWindowPage(window) : nullptr;
    if (child != nullptr)
        frameViewport(child, element);
}

uint64_t htmlPageEmbed(const PrHtmlPage* page) {
    return uint64_t(uintptr_t(page));
}

bool htmlWindowIsCompletelyLoaded(const PrHtmlWindow* window) {
    const PrHtmlPage* page = htmlDocumentPage(window->document);
    return page == nullptr || page->window != window || page->completelyLoaded;
}

HtmlPostResource* PR_NULLABLE htmlPostResourceCopy(const HtmlPostResource* PR_NULLABLE post) {
    if (post == nullptr)
        return nullptr;
    HtmlPostResource* copy = allocZeroed<HtmlPostResource>();
    copy->body = prRawStringClone(&post->body);
    copy->contentType = prRawStringClone(&post->contentType);
    return copy;
}

void htmlPostResourceDestroy(HtmlPostResource* PR_NULLABLE post) {
    if (post == nullptr)
        return;
    prRawStringReset(&post->body);
    prRawStringReset(&post->contentType);
    prMemoryFree(post);
}

bool htmlPageNavigate(PrHtmlWindow* window, const PrHtmlWindow* PR_NULLABLE source, PrStringView url,
        HtmlHistoryCommit commit, uint32_t step, PrFetchReferrerPolicy referrerPolicy, const HtmlPostResource* post) {
    PrHtmlPage* page = htmlDocumentPage(window->document);
    if (page == nullptr || page->window != window)
        return false;
    // A browsing context whose document is unloading does not navigate (html/#navigate).
    if (window->document->unloadCounter != 0)
        return true;
    bool javascript = hasJavascriptScheme(url);
    if (source != nullptr && !htmlWindowAllowedToNavigate(source, window))
        return false;
    // The page's interceptor may take a navigation that a document starts, and leave the page where it is.
    if (!javascript && source != nullptr && page->intercept != nullptr && !page->intercept(page->interceptContext, url))
        return true;
    if (!javascript && page->host.fetcher == nullptr)
        return false;
    // A navigation to another document asks the documents that it would unload before it returns, so that its caller
    // sees what their beforeunload handlers did.
    if (!javascript) {
        fireBeforeUnload(page);
        if (page->discarded || page->window != window)
            return true;
    }
    // A traversal does not replace the ongoing navigation of the iframe's source.
    if (source != nullptr)
        cancelFrameSource(page);
    Navigation* navigation = allocZeroed<Navigation>();
    navigation->page = page;
    navigation->id = page->pendingNavigation = ++page->navigations;
    navigation->url = prRawStringCopy(url);
    // A traversal loads an entry that the session history holds already, as the user's back and forward buttons do, so
    // it reaches no URL that the user's navigations did not. Any other navigation is the document's own.
    navigation->origin = source == nullptr ? prRawStringNull() : htmlWindowOrigin(source);
    navigation->embedderPolicy = source == nullptr ? PrFetchEmbedderPolicy_UnsafeNone : source->embedderPolicy;
    if (source != nullptr) {
        navigation->source = const_cast<PrHtmlWindow*>(source);
        domEventTargetRetain(navigation->source);
        navigation->referrer = prUrlSerialize(source->document->url, PrUrlSerialization_Whole);
        navigation->referrerPolicy = referrerPolicy;
        if (referrerPolicy == PrFetchReferrerPolicy_Default)
            navigation->referrerPolicy = source->document->referrerPolicy;
    }
    navigation->commit = commit;
    navigation->step = step;
    navigation->javascript = javascript;
    // A javascript: URL fetches nothing (html/#navigate-to-a-javascript:-url).
    if (!javascript)
        navigation->post = htmlPostResourceCopy(post);
    // The task belongs to the window, and a closed window runs no tasks, so the answer holds until the task runs.
    navigation->sameOrigin = source != nullptr && htmlWindowIsSameOrigin(source, window);
    htmlWindowQueueTask(window, runNavigation, navigation, dropNavigation);
    return true;
}

HtmlChosenNavigable htmlPageChooseNavigable(PrHtmlWindow* window, PrStringView name, HtmlOpenFlags flags, PrStringView url) {
    HtmlChosenNavigable chosen{.window = nullptr, .type = HtmlWindowType_ExistingOrNone};
    PrHtmlWindow* top = htmlTopWindow(window);
    if (name.size == 0 || prAsciiEqualsFold(name, "_self"))
        chosen.window = window;
    else if (prAsciiEqualsFold(name, "_parent"))
        chosen.window = window->parent != nullptr ? window->parent : window;
    else if (prAsciiEqualsFold(name, "_top"))
        chosen.window = top;
    else if (!prAsciiEqualsFold(name, "_blank"))
        chosen.window = findByName(window, name);
    if (chosen.window != nullptr)
        return chosen;
    // A new top-level traversable, unless the host blocks it, or a sandboxed document asks for it
    // (html/#sandboxed-auxiliary-navigation-browsing-context-flag).
    PrHtmlPage* page = htmlDocumentPage(window->document);
    HtmlSandboxFlags sandbox = window->sandbox;
    if (page == nullptr || page->host.openWindow == nullptr || (sandbox & HtmlSandboxFlag_AuxiliaryNavigation) != 0)
        return chosen;
    HtmlWindowType type = HtmlWindowType_NewAndUnrestricted;
    // A document that is cross-origin with its top-level document, under a same-origin opener policy, opens new
    // contexts only without an opener.
    if (htmlOpenerPolicyIsSameOrigin(window->openerPolicy) && !htmlWindowIsSameOrigin(window, top)) {
        flags |= HtmlOpenFlag_NoOpener;
        name = "_blank";
        type = HtmlWindowType_NewWithNoOpener;
    }
    HtmlWindowOpening fields{
        .source = window,
        .url = url,
        .name = prAsciiEqualsFold(name, "_blank") ? PrStringView("") : name,
        .noopener = (flags & HtmlOpenFlag_NoOpener) != 0,
        .popup = (flags & HtmlOpenFlag_Popup) != 0,
        .activated = prHtmlWindowHasTransientActivation(window),
        .popupSandbox = (sandbox & HtmlSandboxFlag_PropagatesToAuxiliary) != 0 ? sandbox : 0,
        .permitsSource = (sandbox & HtmlSandboxFlag_Navigation) != 0,
    };
    PrHtmlWindowOpening opening{fields};
    PrHtmlPage* opened = page->host.openWindow(page->host.context, page, &opening);
    if (opened == nullptr)
        return chosen;
    htmlWindowConsumeActivation(window);
    chosen.window = opened->window;
    chosen.type = type;
    return chosen;
}

PrStatus htmlPageOpen(PrHtmlWindow* opener, PrHtmlWindow* source, PrStringView url, PrStringView target,
        PrStringView features, PrHtmlWindow* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PrUrl* urlRecord = nullptr;
    if (url.size != 0 && domDocumentParseUrl(source->document, url, &urlRecord) != PrStatus_Ok)
        return PrStatus_Syntax;
    if (target.size == 0)
        target = "_blank";
    RawArray<WindowFeature> tokenized;
    tokenizeFeatures(features, &tokenized);
    bool noreferrer = featureIsSet(tokenized, "noreferrer", false);
    bool noopener = featureIsSet(tokenized, "noopener", false);
    bool popup = popupRequested(tokenized);
    resetFeatures(&tokenized);
    PrFetchReferrerPolicy referrerPolicy = PrFetchReferrerPolicy_Default;
    if (noreferrer) {
        noopener = true;
        referrerPolicy = PrFetchReferrerPolicy_NoReferrer;
    }
    PrRawString serialized = prRawStringCopy("about:blank");
    if (urlRecord != nullptr) {
        prRawStringReset(&serialized);
        serialized = prUrlSerialize(urlRecord, PrUrlSerialization_Whole);
    }
    HtmlOpenFlags flags = HtmlOpenFlags((noopener ? HtmlOpenFlag_NoOpener : 0) | (popup ? HtmlOpenFlag_Popup : 0));
    HtmlChosenNavigable chosen = htmlPageChooseNavigable(opener, target, flags, prRawStringView(&serialized));
    prRawStringReset(&serialized);
    PrHtmlWindow* window = chosen.window;
    if (window == nullptr) {
        prUrlDestroy(urlRecord);
        return PrStatus_Ok;
    }
    if (chosen.type != HtmlWindowType_ExistingOrNone) {
        if (urlRecord == nullptr)
            prUrlCreate("about:blank", nullptr, PrCharset_Utf8, &urlRecord);
        if (prUrlScheme(urlRecord) == "about" && prUrlPath(urlRecord) == "blank") {
            // html/#url-and-history-update-steps: the initial about:blank takes the URL, as about:blank?foo.
            PrDomDocument* document = window->document;
            prUrlDestroy(document->url);
            document->url = urlRecord;
            htmlHistoryUpdate(window, prRawStringNull(), PrHtmlHistoryHandling_Replace);
        } else {
            htmlWindowNavigate(window, source, urlRecord, PrHtmlHistoryHandling_Replace, referrerPolicy);
        }
    } else if (urlRecord != nullptr) {
        htmlWindowNavigate(window, source, urlRecord, PrHtmlHistoryHandling_Push, referrerPolicy);
    }
    // An existing context reached by name takes the caller's context as its opener, unless that would make it its own
    // opener.
    HtmlBrowsingContext* context = window->context;
    if (!noopener && context != opener->context && context->opener != opener->context) {
        htmlBrowsingContextRetain(opener->context);
        htmlBrowsingContextRelease(context->opener);
        context->opener = opener->context;
    }
    if (chosen.type == HtmlWindowType_NewWithNoOpener)
        return PrStatus_Ok;
    bool named = prAsciiEqualsFold(target, "_self") || prAsciiEqualsFold(target, "_parent") || prAsciiEqualsFold(target, "_top");
    if (noopener && !named)
        return PrStatus_Ok;
    *out = window;
    return PrStatus_Ok;
}

void htmlPageClose(PrHtmlWindow* window, PrHtmlWindow* incumbent) {
    HtmlBrowsingContext* context = window->context;
    PrHtmlPage* page = context->page;
    if (page == nullptr || page->window != window || !context->topLevel || context->closing || page->host.closeWindow == nullptr)
        return;
    // html/#script-closable counts the top-level traversable's own entries, not those of its frames.
    bool closable = context->createdByWebContent || htmlHistoryTopLevelEntryCount(window->history) == 1;
    if (!closable || !htmlBrowsingContextIsFamiliar(incumbent, window) || !htmlWindowAllowedToNavigate(incumbent, window))
        return;
    context->closing = true;
    htmlWindowQueueTask(window, closePageTask, page, nullptr);
}

bool htmlPresentationUpdate(PrCssPresentation* presentation, PrLayoutVec extent, PrLayoutVec viewport) {
    sizeEmbeddedSvgs(presentation->document);
    cssPresentationUpdateBoxes(presentation, extent);
    // The boxes that name a reference whose source changed take it again before the layout.
    if (!cssPresentationSvgIdle(presentation) && svgPresentationUpdate(presentation)) {
        cssPresentationUpdateBoxes(presentation, extent);
        svgPresentationUpdate(presentation);
    }
    return cssPresentationUpdateLayout(presentation, viewport);
}

PrStatus htmlPageLoad(PrHtmlPage* page, PrStringView source, PrStringView url, const PrHtmlResponseHeaders* PR_NULLABLE headers) {
    if (page->loading || page->runningScript || page->window->streaming)
        return PrStatus_InvalidState;
    if (headers != nullptr && loadKindOf(headers->contentType) == HtmlLoadKind_HandOff)
        return PrStatus_NotSupported;
    dropDocumentLoad(page);
    PrStatus status = beginDocument(page, url, headers);
    if (status != PrStatus_Ok)
        return status;
    PrDomDocument* document = page->window->document;
    PrDomTag media = mediaHostOf(prRawStringView(&document->contentType));
    if (media != PrDomTag_Unknown)
        return loadMediaDocument(page, media);
    if (headers != nullptr && loadKindOf(headers->contentType) == HtmlLoadKind_Pdf)
        return loadPdfDocument(page, source);
    page->loading = true;
    page->transportCharset = transportCharsetOf(headers);
    page->reparse = PrCharset_None;
    if (document->kind == DomDocumentKind_Xml) {
        startXmlParser(page);
        PrRawString decoded = {};
        prXmlParserAppend(page->xml.parser, domXmlDecode(source, page->transportCharset, &decoded, &document->charset));
        prXmlParserEnd(page->xml.parser);
        prRawStringReset(&decoded);
        status = runXmlParser(page);
        if (!prXmlParserIsEnded(page->xml.parser)) {
            // The parse waits for a script, and continues in tasks once the script runs.
            continueInTasks(page, source);
            return PrStatus_Ok;
        }
        domXmlBuilderReset(&page->xml);
    } else if (isMarkdownDocument(document)) {
        startDecoder(page, markdownCharsetOf(page, source), HtmlConfidence_Certain);
        PrRawString decoded = {};
        HtmlMarkdownBuilder builder;
        htmlMarkdownBuilderInitDocument(&builder, document, HtmlParseFlag_DeclarativeShadowRoots,
            &page->markdownOptions);
        page->parsing = true;
        htmlMarkdownBuilderAppend(&builder,
            prCharsetDecodeView(&page->decoder, source, PrCharsetInput_Final, &decoded));
        htmlMarkdownBuilderEnd(&builder);
        page->parsing = false;
        htmlMarkdownBuilderReset(&builder);
        prRawStringReset(&decoded);
    } else {
        sniffCharset(page, source, true);
        parseHtmlSource(page, source);
        while (page->reparse != PrCharset_None) {
            status = restartDocument(page);
            if (status != PrStatus_Ok) {
                page->loading = false;
                return status;
            }
            parseHtmlSource(page, source);
        }
        status = page->parser.status;
        if (status == PrStatus_Ok && page->parser.paused) {
            // The parse waits for a script, and continues in tasks once the script runs. The load keeps its bytes,
            // which a change of encoding parses again.
            continueInTasks(page, source);
            return PrStatus_Ok;
        }
        htmlParserReset(&page->parser);
    }
    status = finishParse(page, status, true);
    page->loading = false;
    return status;
}

PrStatus htmlPageBeginStreamedLoad(PrHtmlPage* page, PrStringView url, const PrHtmlResponseHeaders* PR_NULLABLE headers) {
    if (page->loading || page->runningScript || page->window->streaming)
        return PrStatus_InvalidState;
    HtmlLoadKind kind = headers != nullptr ? loadKindOf(headers->contentType) : HtmlLoadKind_Html;
    if (kind == HtmlLoadKind_HandOff)
        return PrStatus_NotSupported;
    PrStatus status = beginDocument(page, url, headers);
    if (status != PrStatus_Ok)
        return status;
    PrDomTag media = mediaHostOf(prRawStringView(&page->window->document->contentType));
    if (media != PrDomTag_Unknown)
        return loadMediaDocument(page, media);
    page->window->streaming = true;
    prTextBufferClear(&page->streamInput);
    page->streamRead = 0;
    page->streamEnded = false;
    page->streamQueued = false;
    page->streamSniffed = false;
    page->streamFlushed = false;
    // A PDF reads once its bytes have all arrived.
    page->streamPdf = kind == HtmlLoadKind_Pdf;
    if (page->streamPdf)
        return PrStatus_Ok;
    page->transportCharset = transportCharsetOf(headers);
    page->reparse = PrCharset_None;
    if (isMarkdownDocument(page->window->document)) {
        page->markdown = allocZeroed<HtmlMarkdownBuilder>();
        htmlMarkdownBuilderInitDocument(page->markdown, page->window->document,
            HtmlParseFlag_DeclarativeShadowRoots, &page->markdownOptions);
    } else if (page->window->document->kind == DomDocumentKind_Html) {
        openParser(page);
    } else {
        startXmlParser(page);
    }
    return PrStatus_Ok;
}

void htmlImagesShow(PrHtmlWindow* window) {
    // Settling a decode runs the host's promise callback. The callback may wait for another decode or drop the window's
    // decodes. The loop therefore owns the decodes that it settles, and the window's array receives only new waits.
    RawArray<HtmlImageDecode> decodes = window->imageDecodes;
    window->imageDecodes = RawArray<HtmlImageDecode>{};
    // The arrival count is read before the decodes are checked, so that a texture that arrives during the loop still
    // requests a frame.
    if (window->textures != nullptr)
        window->decodeArrivals = prTextureCacheArrivals(window->textures);
    uint32_t kept = 0;
    for (uint32_t i = 0; i < decodes.count; ++i) {
        HtmlImageDecode decode = decodes.data[i];
        if (!decodeSettles(window, decode))
            decodes.data[kept++] = decode;
    }
    decodes.count = kept;
    // The decodes that still wait precede the decodes that began during the loop. Both groups keep the order in which
    // they began.
    decodes.append(window->imageDecodes.data, window->imageDecodes.count);
    window->imageDecodes.reset();
    window->imageDecodes = decodes;
}

void htmlImageWaitDecode(PrHtmlWindow* window, PrDomElement* element, const PrHtmlPromise* PR_NULLABLE promise) {
    DomElementState* state = domElementState(element);
    domNodeHold(element);
    bool available = state->image == PrDomImageState_CompletelyAvailable && !state->imageFetching;
    window->imageDecodes.push(HtmlImageDecode{
        element, state->generation, prRawStringClone(&state->imageUrl), available,
        promise != nullptr ? *promise : PrHtmlPromise{}, nullptr,
    });
    htmlImagesQueue(window);
}

void htmlImagesQueue(PrHtmlWindow* window) {
    if (window->decodesQueued || window->imageDecodes.count == 0)
        return;
    window->decodesQueued = true;
    htmlWindowQueueTask(window, [](void* data) {
        PrHtmlWindow* queued = static_cast<PrHtmlWindow*>(data);
        queued->decodesQueued = false;
        htmlImagesShow(queued);
    }, window, [](void* data) { static_cast<PrHtmlWindow*>(data)->decodesQueued = false; });
}

bool htmlImagesWantFrame(const PrHtmlWindow* window) {
    return window->imageDecodes.count != 0 && window->textures != nullptr &&
        prTextureCacheArrivals(window->textures) != window->decodeArrivals;
}

void htmlImagesDrop(PrHtmlWindow* window) {
    RawArray<HtmlImageDecode> decodes = window->imageDecodes;
    window->imageDecodes = RawArray<HtmlImageDecode>{};
    for (HtmlImageDecode& decode : decodes) {
        // A discarded document's request fires no event.
        if (decode.events != nullptr) {
            --decode.events->delayingFetches;
            decode.events = nullptr;
        }
        settleDecode(decode, false);
    }
    decodes.reset();
}

PrHtmlPage* htmlPageCreate(const PrHtmlHost* host, const HtmlPageOptions* PR_NULLABLE options) {
    HtmlPageOptions setup = options != nullptr ? *options : HtmlPageOptions{};
    PrHtmlPage* page = allocZeroed<PrHtmlPage>();
    page->window = htmlWindowCreate();
    page->host = *host;
    const PrHtmlWindowOpening* opening = setup.opening;
    // An opened page runs where the page that opens it does, so that their scripts reach each other's objects.
    if (opening != nullptr)
        page->host.agent = opening->source->agent;
    HtmlBrowsingContextGroup* group = nullptr;
    if (opening != nullptr && !opening->noopener)
        group = htmlTopWindow(opening->source)->context->group;
    HtmlBrowsingContextKind kind =
        setup.parent == nullptr ? HtmlBrowsingContextKind_TopLevel : HtmlBrowsingContextKind_Nested;
    page->context = htmlBrowsingContextCreate(page, kind, group);
    page->window->context = page->context;
    htmlBrowsingContextRetain(page->context);
    page->context->window = page->window;
    // An initial about:blank is potentially trustworthy (secure-contexts/#is-url-trustworthy), unless it inherits the
    // secureness of its top-level window or its opener.
    page->window->secureContext = true;
    if (setup.parent != nullptr) {
        page->window->parent = setup.parent;
        domEventTargetRetain(setup.parent);
        page->window->embedderPolicy = setup.parent->embedderPolicy;
        page->window->openerPolicy = inheritedOpenerPolicy(setup.parent);
        page->window->secureContext = htmlTopWindow(setup.parent)->secureContext;
        page->initiatorEmbedderPolicy = setup.parent->embedderPolicy;
    }
    page->window->sandbox = setup.sandbox;
    if (opening != nullptr)
        applyOpening(page, opening);
    shareWithWindow(page, page->window);
    // A frame's entries are in its top-level traversable's joint session history, and a top-level browsing context with
    // no history of its host's keeps its own. A frame's and an owned history's first entry is the initial
    // about:blank's.
    page->ownsHistory = setup.parent == nullptr && page->host.sessionHistory == nullptr;
    if (setup.parent != nullptr) {
        page->window->history = setup.parent->history;
        page->window->historyNavigable = ++page->window->history->navigables;
    } else {
        page->window->history = page->ownsHistory ? prHtmlSessionHistoryCreate() : page->host.sessionHistory;
    }
    if (setup.parent != nullptr || page->ownsHistory)
        page->window->historyDocument = htmlHistoryCommit(page->window->history, page->window->historyNavigable,
            "about:blank", HtmlHistoryCommit_Initial, 0);
    page->ownsAgent = page->host.agent == nullptr;
    if (page->ownsAgent) {
        page->window->agent = prDomAgentCreate(page->window->clock, nullptr);
    } else {
        page->window->agent = page->host.agent;
    }
    domAgentAddGlobal(page->window->agent, page, &kWindowTasks);
    cssMediaEnvironmentInit(&page->window->media, page->host.execute != nullptr);
    page->defaultCharset = PrCharset_Windows1252;
    page->display = prAppDisplayDefault();
    page->devicePointers = prAppPointersDefault();
    page->visibility = PrHtmlVisibility_Visible;
    cssMediaEnvironmentSetDisplay(&page->window->media, page->display);
    prHtmlPageSetViewport(page, PrVec2{800, 600});
    page->documentHost = DomDocumentHost{
        .context = page,
        .agent = page->window->agent,
        .fetch = fetchHost,
        .compress = page->host.compress,
        .decodeImage = decodeImage,
        .decodesImageType = decodesImageType,
        .updatePresentation = updatePresentationNow,
        .viewport = viewportNow,
        .sameOriginContainer = sameOriginContainer,
        .sheetsChanged = sheetsChanged,
        .queueTask = queueTask,
        .queueDelayingTask = queueDelayingTask,
        .compile = compileHandler,
        .embedChanged = embedChanged,
        .embedRemoved = embedRemoved,
        .embedAdopted = embedAdopted,
        .embedAdoptedAway = embedAdoptedAway,
        .prepareScript = prepareConnectedScript,
        .elementState = elementState,
        .activates = activates,
        .activate = activate,
        .preActivate = [](void* PR_NULLABLE, PrDomElement* element, DomActivationSaved* saved) {
            if (htmlInputActivates(element))
                htmlInputPreActivate(element, saved);
        },
        .cancelActivation = [](void* PR_NULLABLE, PrDomElement* element, const DomActivationSaved* saved) {
            if (htmlInputActivates(element))
                htmlInputCancelActivation(element, saved);
        },
    };
    newDocument(page);
    if (page->host.windowOpened != nullptr)
        page->host.windowOpened(page->host.context, page);
    return page;
}

} // namespace pr_impl

using namespace pr_impl;

bool prHtmlWindowOpeningIsPopup(const PrHtmlWindowOpening* opening) {
    return opening->popup;
}

bool prHtmlWindowOpeningIsActivated(const PrHtmlWindowOpening* opening) {
    return opening->activated;
}

PrStringView prHtmlWindowOpeningUrl(const PrHtmlWindowOpening* opening) {
    return opening->url;
}

PrHtmlPage* prHtmlPageCreate(const PrHtmlHost* host) {
    return htmlPageCreate(host, nullptr);
}

PrHtmlPage* prHtmlPageOpen(const PrHtmlHost* host, const PrHtmlWindowOpening* opening) {
    HtmlPageOptions options{.opening = opening};
    return htmlPageCreate(host, &options);
}

void prHtmlPageDestroy(PrHtmlPage* PR_NULLABLE page) {
    if (page == nullptr)
        return;
    domAgentRemoveGlobal(page->window->agent, page);
    if (page->scriptCreated)
        htmlParserReset(&page->parser);
    prRawStringReset(&page->targetName);
    domEventTargetRelease(page->initiator);
    prRawStringReset(&page->nextReferrer);
    htmlPostResourceDestroy(page->nextPost);
    prRawStringReset(&page->languages);
    for (uint32_t i = 0; i < page->children.count; ++i)
        prHtmlPageDestroy(page->children.data[i]);
    page->children.reset();
    page->window->frames.reset();
    htmlSvgImagesReset(page);
    prTextBufferReset(&page->streamInput);
    dropDocumentLoad(page);
    dropFetches(page);
    domXmlBuilderReset(&page->xml);
    dropAvailableImages(page);
    releaseWaiting(page);
    dropModules(page);
    page->deferred.reset();
    page->soon.reset();
    page->inOrder.reset();
    dropElementEvents(page);
    page->elementEvents.reset();
    page->unrenderedEmbeds.reset();
    htmlPointersReset(page);
    htmlImagesDrop(page->window);
    closeWindow(page);
    if (page->host.closed != nullptr)
        page->host.closed(page->host.context, page);
    dropMarkdown(page);
    if (page->ownsHistory)
        prHtmlSessionHistoryDestroy(static_cast<PrHtmlSessionHistory*>(page->window->history));
    discardDocument(page);
    if (page->ownsAgent)
        domAgentDestroy(page->window->agent);
    htmlBrowsingContextDiscard(page->context);
    htmlBrowsingContextRelease(page->context);
    domEventTargetRelease(page->window);
    prMemoryFree(page);
}

void prHtmlPageTraverse(PrHtmlPage* page, int32_t delta) {
    htmlHistoryTraverse(page->window, delta);
}

PrHtmlWindow* prHtmlPageWindow(PrHtmlPage* page) {
    return page->window;
}

PrHtmlPage* PR_NULLABLE prHtmlWindowPage(PrHtmlWindow* window) {
    PrHtmlPage* page = htmlDocumentPage(window->document);
    return page != nullptr && page->window == window ? page : nullptr;
}

PrDomAgent* prHtmlPageAgent(PrHtmlPage* page) {
    return page->window->agent;
}

const PrClock* prHtmlPageClock(const PrHtmlPage* page) {
    return page->window->clock;
}

PrStatus prHtmlPageLoad(PrHtmlPage* page, PrStringView source, PrStringView url,
        const PrHtmlResponseHeaders* PR_NULLABLE headers) {
    PrStatus status = htmlPageLoad(page, source, url, headers);
    // The load stands for the task that a navigation's response parses in, which ends in a microtask checkpoint
    // (html/#event-loop-processing-model). Within a task, or within script, the checkpoint comes as that ends.
    PrDomAgent* agent = page->window->agent;
    if (!agent->runningTask && !domAgentScriptRunning(agent))
        domAgentCheckpoint(agent);
    return status;
}

PrStatus prHtmlPageBeginLoad(PrHtmlPage* page, PrStringView url, const PrHtmlResponseHeaders* PR_NULLABLE headers) {
    if (page->loading || page->runningScript || page->window->streaming)
        return PrStatus_InvalidState;
    dropDocumentLoad(page);
    return htmlPageBeginStreamedLoad(page, url, headers);
}

void prHtmlPageAppendLoad(PrHtmlPage* page, PrStringView bytes) {
    if (!page->window->streaming || page->streamEnded)
        return;
    prTextBufferAppend(&page->streamInput, bytes);
    queueStream(page);
}

void prHtmlPageEndLoad(PrHtmlPage* page) {
    if (!page->window->streaming || page->streamEnded)
        return;
    page->streamEnded = true;
    queueStream(page);
}

PrStatus prHtmlPageNavigate(PrHtmlPage* page, PrStringView url) {
    if (page->loading || page->runningScript)
        return PrStatus_InvalidState;
    // A URL that does not parse leaves a document that is still loading in place.
    PrUrl* parsed = nullptr;
    PrStatus status = prUrlCreate(url, nullptr, PrCharset_Utf8, &parsed);
    prUrlDestroy(parsed);
    if (status != PrStatus_Ok)
        return status;
    abortDocument(page);
    domEventTargetRelease(page->initiator);
    page->initiator = nullptr;
    return startNavigation(page, url, PrStringView{});
}

void prHtmlPageImportModule(PrHtmlPage* page, PrStringView url, PrHtmlModuleType type, PrHtmlImportFn done,
        void* PR_NULLABLE context) {
    PR_ASSERT(page->host.parseModule != nullptr);
    // An import() fetches with the credentials of the default script fetch options
    // (html/#default-script-fetch-options).
    RawArray<HtmlModuleIndex> added;
    HtmlModuleIndex root = addModule(page, url, type, PrFetchCredentials_SameOrigin, &added);
    if (added.count != 0)
        fetchModule(page, root);
    added.reset();
    page->moduleWaits.push(HtmlModuleWait{.root = root, .done = done, .context = context});
    queueModules(page);
}

PrStatus prHtmlPageFetch(PrHtmlPage* page, const PrFetchClientRequest* request, PrFetchResultFn done, void* PR_NULLABLE context) {
    PR_ASSERT(request->mode != PrFetchMode_Navigate);
    PR_ASSERT(request->headers != nullptr || request->headerCount == 0);
    PrUrl* base = domDocumentBaseUrl(page->window->document);
    PrUrl* parsed = nullptr;
    PrStatus status = prUrlCreate(request->url, base, PrCharset_Utf8, &parsed);
    prUrlDestroy(base);
    if (status != PrStatus_Ok)
        return PrStatus_InvalidData;
    PrRawString authorization = prRawStringNull();
    if (prUrlUsername(parsed).size != 0 || prUrlPassword(parsed).size != 0) {
        if (!request->useUrlCredentials) {
            prUrlDestroy(parsed);
            return PrStatus_InvalidData;
        }
        authorization = urlAuthorization(parsed);
        prUrlSetComponent(parsed, PrUrlComponent_Username, "");
        prUrlSetComponent(parsed, PrUrlComponent_Password, "");
    }
    PrRawString url = prUrlSerialize(parsed, PrUrlSerialization_ExcludeFragment);
    prUrlDestroy(parsed);
    FetchSettings settings{request->mode, request->credentials, false};
    HtmlFetch* fetch = createFetch(page, prRawStringView(&url), DomFetchDestination_Empty, settings);
    prRawStringReset(&url);
    fetch->initiator = request->initiator;
    fetch->keepalive = request->keepalive;
    if (request->referrerPolicy != PrFetchReferrerPolicy_Default)
        fetch->referrerPolicy = request->referrerPolicy;
    if (request->referrer.data != nullptr) {
        prRawStringReset(&fetch->referrer);
        if (request->referrer.size != 0)
            fetch->referrer = prRawStringCopy(request->referrer);
    }
    fetch->scriptDone = done;
    fetch->data = context;
    fetch->redirect = request->redirect;
    if (request->method.data != nullptr)
        fetch->method = prRawStringCopy(request->method);
    for (uint32_t i = 0; i < request->headerCount; ++i) {
        fetch->requestHeaders.push(HtmlFetchHeader{
            prRawStringCopy(request->headers[i].name),
            prRawStringCopy(request->headers[i].value),
        });
    }
    fetch->urlAuthorization = authorization;
    if (request->body.size != 0)
        fetch->requestBody.append(request->body.data, uint32_t(request->body.size));
    // A data: URL is answered whatever the method (fetch/#scheme-fetch), as a document's is, but in a task.
    if (prAsciiStartsWithFold(prRawStringView(&fetch->url), "data:")) {
        PrRawString body = {};
        status = prUrlProcessData(prRawStringView(&fetch->url), &body, &fetch->contentType);
        if (status == PrStatus_Ok) {
            fetch->responseStatus = 200;
            fetch->responseUrl = prRawStringCopy(prRawStringView(&fetch->url));
            fetch->body.append(reinterpret_cast<const uint8_t*>(prRawStringView(&body).data),
                uint32_t(prRawStringView(&body).size));
            fetch->responseHeaders.push(HtmlFetchHeader{
                prRawStringCopy("Content-Type"),
                prRawStringCopy(prRawStringView(&fetch->contentType)),
            });
        }
        prRawStringReset(&body);
        answerFetch(fetch, status == PrStatus_Ok ? PrStatus_Ok : PrStatus_InvalidData);
    } else if (fetch->fetcher == nullptr) {
        answerFetch(fetch, PrStatus_NotSupported);
    } else {
        postFetch(fetch);
    }
    return PrStatus_Ok;
}

void prHtmlPageCancelFetch(PrHtmlPage* page, void* PR_NULLABLE context) {
    for (HtmlFetch* fetch = page->fetches; fetch != nullptr; fetch = fetch->next) {
        if (fetch->scriptDone == nullptr || fetch->data != context || fetch->cancelled)
            continue;
        fetch->cancelled = true;
        // A fetch whose response arrived waits for its task, which then passes nothing on. Any other stops.
        if (!fetch->answered)
            dropFetch(fetch);
        return;
    }
}

bool prHtmlPageIsNavigating(const PrHtmlPage* page) {
    return page->documentLoad != nullptr && !page->documentLoad->responded;
}

bool prHtmlPageIsFetching(const PrHtmlPage* page) {
    if (page->documentLoad != nullptr)
        return true;
    for (const HtmlFetch* fetch = page->fetches; fetch != nullptr; fetch = fetch->next) {
        if (!fetch->answered)
            return true;
    }
    return false;
}

bool prHtmlPageRendersNext(const PrHtmlPage* page) {
    return htmlWindowWantsFrame(page->window);
}

uint32_t prHtmlPageFetchCount(const PrHtmlPage* page) {
    uint32_t count = page->documentLoad != nullptr ? 1 : 0;
    for (const HtmlFetch* fetch = page->fetches; fetch != nullptr; fetch = fetch->next)
        count += fetch->answered ? 0 : 1;
    return count;
}

uint32_t prHtmlPageFetchUrls(const PrHtmlPage* page, PrStringView* PR_NULLABLE out, uint32_t capacity) {
    uint32_t count = 0;
    if (page->documentLoad != nullptr) {
        if (count < capacity)
            out[count] = prRawStringView(&page->documentLoad->url);
        ++count;
    }
    for (const HtmlFetch* fetch = page->fetches; fetch != nullptr; fetch = fetch->next) {
        if (fetch->answered)
            continue;
        if (count < capacity)
            out[count] = prRawStringView(&fetch->url);
        ++count;
    }
    return count;
}

uint64_t prHtmlPageFetchesStarted(const PrHtmlPage* page) {
    uint64_t count = page->fetchesStarted;
    for (uint32_t i = 0; i < page->children.count; ++i)
        count += prHtmlPageFetchesStarted(page->children.data[i]);
    return count;
}

bool prHtmlPageIsRenderBlocked(PrHtmlPage* page) {
    return htmlWindowRenderBlocked(page->window);
}

bool prHtmlPageSetMediaFeature(PrHtmlPage* page, PrCssDescriptor feature, PrStringView value) {
    cssPresentationDocumentMediaChanged(page->window->document);
    return cssMediaEnvironmentSet(&page->window->media, feature, value);
}

void prHtmlPageSetPrint(PrHtmlPage* page, const PrHtmlPrintDesc* PR_NULLABLE print) {
    bool printed = print != nullptr;
    // The first page's area reaches styles through the extent that the presentation is next updated in
    // (htmlPageContainingExtent), which restyles the elements that read it. Only the medium changes media queries.
    bool medium = printed != page->printed ||
        (printed && (print->paper.x != page->print.paper.x || print->paper.y != page->print.paper.y));
    page->printed = printed;
    page->print = printed ? *print : PrHtmlPrintDesc{};
    if (!medium)
        return;
    cssMediaEnvironmentSetType(&page->window->media, printed ? PrCssMediaType_Print : PrCssMediaType_Screen);
    setExtentFeatures(page, printed ? print->paper : page->viewport);
    cssPresentationDocumentMediaChanged(page->window->document);
}

void prHtmlPageSetDefaultCharset(PrHtmlPage* page, PrCharset charset) {
    PR_ASSERT(charset != PrCharset_None && charset < PrCharset_Count);
    page->defaultCharset = charset;
}

void prHtmlPageSetViewport(PrHtmlPage* page, PrVec2 extent) {
    if (page->viewport.x == extent.x && page->viewport.y == extent.y)
        return;
    page->viewport = extent;
    // Media queries see the paper while the document is printed.
    if (page->printed)
        return;
    setExtentFeatures(page, extent);
    cssPresentationDocumentMediaChanged(page->window->document);
}

PrVec2 prHtmlPageLayoutExtent(PrHtmlPage* page) {
    PrVec2 extent{};
    viewportNow(page, &extent);
    return extent;
}

void prHtmlPageSetDisplay(PrHtmlPage* page, const PrAppDisplay* display) {
    page->display = *display;
    if (cssMediaEnvironmentSetDisplay(&page->window->media, *display))
        cssPresentationDocumentMediaChanged(page->window->document);
    for (uint32_t i = 0; i < page->children.count; ++i)
        prHtmlPageSetDisplay(page->children.data[i], display);
}

void prHtmlPageSetUserPreferences(PrHtmlPage* page, const PrAppUserPreferences* preferences) {
    page->preferences = *preferences;
    if (cssMediaEnvironmentSetUserPreferences(&page->window->media, *preferences))
        cssPresentationDocumentMediaChanged(page->window->document);
    // Each frame keeps the color scheme that its iframe element gives it.
    for (uint32_t i = 0; i < page->children.count; ++i) {
        PrHtmlPage* child = page->children.data[i];
        PrAppUserPreferences taken = *preferences;
        taken.colorScheme = child->preferences.colorScheme;
        prHtmlPageSetUserPreferences(child, &taken);
    }
}

void prHtmlPageSetPointers(PrHtmlPage* page, PrAppPointers pointers) {
    page->devicePointers = pointers;
    if (cssMediaEnvironmentSetPointers(&page->window->media, pointers))
        cssPresentationDocumentMediaChanged(page->window->document);
    for (uint32_t i = 0; i < page->children.count; ++i)
        prHtmlPageSetPointers(page->children.data[i], pointers);
}

PrAppPointers prHtmlPagePointers(const PrHtmlPage* page) {
    return page->devicePointers;
}

void prHtmlPageSetLanguages(PrHtmlPage* page, PrStringView languages) {
    if (prRawStringView(&page->languages) == languages && !prRawStringIsNull(&page->languages))
        return;
    bool changed = !prRawStringIsNull(&page->languages);
    prRawStringReset(&page->languages);
    page->languages = prRawStringCopy(languages);
    prRawStringReset(&page->window->languages);
    page->window->languages = prRawStringClone(&page->languages);
    if (changed)
        queueLanguageChange(page->window);
    for (uint32_t i = 0; i < page->children.count; ++i)
        prHtmlPageSetLanguages(page->children.data[i], languages);
}

void prHtmlPageSetVisibility(PrHtmlPage* page, PrHtmlVisibility visibility) {
    if (page->visibility == visibility)
        return;
    page->visibility = visibility;
    queueVisibilityChange(page->window);
    for (uint32_t i = 0; i < page->children.count; ++i)
        prHtmlPageSetVisibility(page->children.data[i], visibility);
}

void prHtmlPageInvalidateHostStates(PrHtmlPage* page, PrDomHostState states) {
    if (page->presentation != nullptr)
        cssPresentationHostStatesChanged(page->presentation, states);
    for (uint32_t i = 0; i < page->children.count; ++i)
        prHtmlPageInvalidateHostStates(page->children.data[i], states);
}

PrCssPresentation* PR_NULLABLE prHtmlPagePresentation(PrHtmlPage* page) {
    return page->presentation;
}

bool prHtmlPresentationUpdate(PrCssPresentation* presentation, PrLayoutVec extent) {
    return htmlPresentationUpdate(presentation, extent, extent);
}

PrClockTime prHtmlPageTimeOrigin(PrHtmlPage* page) {
    return page->window->timeOrigin;
}

PrRawString prHtmlPageIconUrl(PrHtmlPage* page) {
    const PrDomDocument* document = page->window->document;
    PrRawString found = htmlLinkIconUrl(document, page->host.images);
    if (!prRawStringIsNull(&found) || document->url == nullptr)
        return found;
    PrStringView scheme = prUrlScheme(document->url);
    if (scheme != "http" && scheme != "https")
        return found;
    PrUrl* url = nullptr;
    if (domDocumentParseUrl(document, "/favicon.ico", &url) == PrStatus_Ok)
        found = prUrlSerialize(url, PrUrlSerialization_Whole);
    prUrlDestroy(url);
    return found;
}

