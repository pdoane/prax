// Mail in HTML (pr/html_mail.h).
//
// When a message is shown, the parts that the page's URLs can refer to are decoded into blobs. The fetcher serves
// requests from those blobs on its loop, so the loop never reads the message itself. `mutex` guards the parts and the
// remote content policy, which showing a new message replaces, and the count of what the policy blocked.

#include "pr/html_mail.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/blob.h"
#include "pr/charset.h"
#include "pr/charset_names.h"
#include "pr/dom.h"
#include "pr/fetch_intercept.h"
#include "pr/memory.h"
#include "pr/mutex.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "html/src/html_page.h"

namespace pr_impl {

// A part that a URL in the page can refer to: by its Content-ID, or by its index for a part viewed on its own.
struct HtmlMailPart {
    PrRawString contentId;          // empty for a part referred to by index
    uint32_t index;
    PrRawString type;
    const PrBlob* bytes;
};

struct HtmlMail {
    PrHtmlMailDesc desc;
    PrFetchNetwork* fetcher;
    PrHtmlPage* page;
    PrMutex mutex;
    RawArray<HtmlMailPart> parts;
    PrHtmlMailRemote remote;
    uint32_t blocked;
};

namespace {

// The URL of the document that shows a message. An about: URL has an opaque origin (url/#concept-url-origin), which
// keeps the message apart from every web origin.
constexpr PrStringView kMessageUrl = "about:message";

// The scheme of URLs that refer to a part by index.
constexpr PrStringView kPartScheme = "part:";

void freeParts(RawArray<HtmlMailPart>* parts) {
    for (HtmlMailPart& part : *parts) {
        prRawStringReset(&part.contentId);
        prRawStringReset(&part.type);
        prBlobRelease(part.bytes);
    }
    parts->reset();
}

// The parts and the remote content policy that a message brings, on their way to the network's loop.
struct PartsSwap {
    HtmlMail* mail;
    RawArray<HtmlMailPart> parts;
    PrHtmlMailRemote remote;
};

// Replaces the parts that the fetcher serves, and the remote content policy, taking `parts`. Call it before loading the
// document that they serve. The fetcher asks for answers in tasks on the network's loop, so the replacement is a task
// there too: the requests that the current document has asked for run before it and are answered as that document
// allows, and the next document's requests run after it, even when the loop is behind.
void setParts(HtmlMail* mail, RawArray<HtmlMailPart>* parts, PrHtmlMailRemote remote) {
    PartsSwap* swap = allocZeroed<PartsSwap>();
    swap->mail = mail;
    swap->parts = *parts;
    swap->remote = remote;
    *parts = RawArray<HtmlMailPart>{};
    prNetPost(mail->desc.net, [](void* PR_NULLABLE context) {
        PartsSwap* held = static_cast<PartsSwap*>(context);
        HtmlMail* target = held->mail;
        prMutexLock(&target->mutex);
        RawArray<HtmlMailPart> old = target->parts;
        target->parts = held->parts;
        target->remote = held->remote;
        target->blocked = 0;
        prMutexUnlock(&target->mutex);
        freeParts(&old);
        prMemoryFree(held);
    }, swap);
}

// Adds a decoded copy of `part` to `parts`, keyed by its Content-ID, or by `index` if `byIndex` is set.
void addPart(RawArray<HtmlMailPart>* parts, const PrMimePart& part, uint32_t index, bool byIndex) {
    PrTextBuffer bytes = {};
    prMimePartDecode(&part, &bytes);
    parts->push(HtmlMailPart{
        .contentId = prRawStringCopy(byIndex ? PrStringView("") : part.contentId),
        .index = index,
        .type = prRawStringCopy(part.type),
        .bytes = prBlobCopy(prStringBytes(prTextBufferView(&bytes))),
    });
    prTextBufferReset(&bytes);
}

// Returns the part index in a part: URL, or UINT32_MAX if it has none.
uint32_t indexOf(PrStringView url) {
    PrStringView digits = prStringFrom(url, kPartScheme.size);
    uint32_t index = 0;
    for (char c : digits) {
        if (!prAsciiIsDigit(c) || index > 1000000)
            return UINT32_MAX;
        index = index * 10 + uint32_t(c - '0');
    }
    return digits.isEmpty() ? UINT32_MAX : index;
}

// Answers `request` with the part that its URL refers to and returns true, or returns false if it refers to no part.
// Called on the network's loop.
bool answerPart(HtmlMail* mail, PrFetchInterceptRequest* request) {
    PrStringView url = request->desc.url;
    PrTextBuffer contentId = {};
    bool cid = prMimeHeaderIdOfUrl(url, "cid", &contentId);
    if (!cid && !prAsciiStartsWithFold(url, kPartScheme))
        return false;
    uint32_t index = cid ? UINT32_MAX : indexOf(url);
    const PrBlob* bytes = nullptr;
    PrRawString type = prRawStringNull();
    prMutexLock(&mail->mutex);
    for (const HtmlMailPart& part : mail->parts) {
        PrStringView id = prRawStringView(&part.contentId);
        bool named = id.size == 0 && part.index == index;
        if (cid)
            named = id.size != 0 && id == prTextBufferView(&contentId);
        if (named) {
            bytes = part.bytes;
            prBlobRetain(bytes);
            type = prRawStringCopy(prRawStringView(&part.type));
            break;
        }
    }
    prMutexUnlock(&mail->mutex);
    prTextBufferReset(&contentId);
    if (bytes == nullptr) {
        prFetchInterceptRequestFail(request, PrNetError_Blocked);
        return true;
    }
    PrFetchHeader header = {.name = "Content-Type", .value = prRawStringView(&type)};
    PrFetchInterceptResponse response = {
        .status = 200,
        .type = PrFetchResponseType_Basic,
        .headers = &header,
        .headerCount = 1,
        .body = prBlobBytes(bytes),
    };
    prFetchInterceptRequestRespond(request, &response);
    prBlobRelease(bytes);
    prRawStringReset(&type);
    return true;
}

// Returns true if a request for `destination` loads content that displays a message: an image, a style sheet, a font,
// or media.
bool showsMessage(PrFetchDestination destination) {
    return destination == PrFetchDestination_Image || destination == PrFetchDestination_Style ||
        destination == PrFetchDestination_Font || destination == PrFetchDestination_Media;
}

// Answers a request from the page: from the message's parts, as remote content that the host's fetcher loads if the
// message may load it, or with a refusal.
void answer(void* PR_NULLABLE context, PrFetchInterceptRequest* request) {
    HtmlMail* mail = static_cast<HtmlMail*>(context);
    if (answerPart(mail, request))
        return;
    PrStringView url = request->desc.url;
    bool remote = prAsciiStartsWithFold(url, "https:") || prAsciiStartsWithFold(url, "http:");
    if (remote && showsMessage(request->desc.destination)) {
        prMutexLock(&mail->mutex);
        bool load = mail->remote == PrHtmlMailRemote_Load && mail->desc.host.fetcher != nullptr;
        mail->blocked += load ? 0 : 1;
        prMutexUnlock(&mail->mutex);
        if (load) {
            request->desc.credentials = PrFetchCredentials_Omit;
            request->desc.referrer = {};
            prFetchInterceptRequestPass(request);
            return;
        }
    }
    prFetchInterceptRequestFail(request, PrNetError_Blocked);
}

void load(HtmlMail* mail, PrStringView source, PrStringView type) {
    PrHtmlResponseHeaders headers = {.contentType = type};
    prHtmlPageLoad(mail->page, source, kMessageUrl, &headers);
}

// Hands `url`, which the user followed, to the host if it is an http:, https: or mailto: URL. Any other scheme, such as
// file: or a scheme that an application registered, is opened nowhere.
void follow(HtmlMail* mail, PrStringView url) {
    bool opens = prAsciiStartsWithFold(url, "https:") || prAsciiStartsWithFold(url, "http:") ||
        prAsciiStartsWithFold(url, "mailto:");
    if (opens && mail->desc.follow != nullptr)
        mail->desc.follow(mail->desc.followContext, url);
}

// Follows the URL of a window that a link would open, as a link in the page does, and opens no window. Only a link
// opens one, since the page runs no script. `page` is the mail page or the page of one of its frames, which share its
// interceptor's context.
PrHtmlPage* PR_NULLABLE openWindow(void* PR_NULLABLE, PrHtmlPage* page, const PrHtmlWindowOpening* opening) {
    follow(static_cast<HtmlMail*>(page->interceptContext), prHtmlWindowOpeningUrl(opening));
    return nullptr;
}

// Loads the HTML `part` from its bytes, which the page decodes from the part's charset, if its Content-Type names one
// that the Encoding Standard knows, or as its bytes declare. The page's type names the charset by its standard name, so
// that a parameter from the message cannot add others.
void loadHtml(HtmlMail* mail, const PrMimePart& part) {
    PrTextBuffer bytes = {};
    prMimePartDecode(&part, &bytes);
    PrTextBuffer type = {};
    prTextBufferAppend(&type, "text/html");
    PrCharset charset = prCharsetFromLabel(part.charset);
    if (charset != PrCharset_None) {
        prTextBufferAppend(&type, "; charset=");
        prTextBufferAppend(&type, prCharsetName(charset));
    }
    load(mail, prTextBufferView(&bytes), prTextBufferView(&type));
    prTextBufferReset(&type);
    prTextBufferReset(&bytes);
}

// Gives a frame's page, at any depth, the mail page's way of opening a window, which hands the link to the host.
void adoptFrame(void* PR_NULLABLE, PrHtmlPage*, PrHtmlHost* child) {
    child->openWindow = openWindow;
    child->frame = adoptFrame;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

struct PrHtmlMail : HtmlMail {};

PrHtmlMail* prHtmlMailCreate(const PrHtmlMailDesc* desc) {
    PrHtmlMail* mail = allocZeroed<PrHtmlMail>();
    mail->desc = *desc;
    prMutexInit(&mail->mutex);
    // The mail's fetches are timed on its page's clock, which is the host's, or else its agent's.
    const PrClock* PR_NULLABLE clock = desc->host.clock;
    if (clock == nullptr && desc->host.agent != nullptr)
        clock = prDomAgentClock(desc->host.agent);
    PrFetchInterceptDesc fetch = {
        .net = desc->net,
        .clock = clock,
        .request = answer,
        .context = mail,
        .next = desc->host.fetcher,
    };
    mail->fetcher = prFetchInterceptCreate(&fetch);
    PrHtmlHost host = desc->host;
    host.fetcher = mail->fetcher;
    // No script runs, and no frame gets hooks of its own: a frame's page takes the mail page's fetcher, and opens a
    // window as the mail page does.
    host.execute = nullptr;
    host.parseModule = nullptr;
    host.compile = nullptr;
    host.evaluate = nullptr;
    host.openWindow = openWindow;
    host.frame = adoptFrame;

    mail->page = prHtmlPageCreate(&host);
    // Mail that declares no charset at all is most likely UTF-8.
    prHtmlPageSetDefaultCharset(mail->page, PrCharset_Utf8);
    // A link that the user follows goes to the host, and the page, and each frame's page, stays where it is.
    mail->page->intercept = [](void* PR_NULLABLE context, PrStringView url) {
        follow(static_cast<HtmlMail*>(context), url);
        return false;
    };
    mail->page->interceptContext = mail;
    return mail;
}

void prHtmlMailDestroy(PrHtmlMail* PR_NULLABLE mail) {
    if (mail == nullptr)
        return;
    prHtmlPageDestroy(mail->page);
    // Destroy the fetcher on its loop, after the page, so that cancellations of the page's abandoned fetches run first,
    // and so do the parts' replacements.
    prNetPostBlocking(mail->desc.net, [](void* PR_NULLABLE fetcher) {
        prFetchNetworkDestroy(static_cast<PrFetchNetwork*>(fetcher));
    }, mail->fetcher);
    freeParts(&mail->parts);
    prMutexReset(&mail->mutex);
    prMemoryFree(mail);
}

PrHtmlPage* prHtmlMailPage(PrHtmlMail* mail) {
    return mail->page;
}

void prHtmlMailShow(PrHtmlMail* mail, const PrMimeMessage* message, uint32_t part, PrHtmlMailRemote remote) {
    // A cid: URL names a leaf part's bytes. A multipart part's body, or an enclosed message's, holds the bodies of the
    // parts within it, so decoding each container with a Content-ID would copy the message once per level of nesting.
    RawArray<HtmlMailPart> parts;
    const PrMimePart* items = prMimeMessageParts(message);
    for (uint32_t i = 0; i < prMimeMessagePartCount(message); ++i) {
        const PrMimePart& item = items[i];
        bool leaf = item.end == i + 1 && !prStringStartsWith(item.type, "multipart/") &&
            !prStringStartsWith(item.type, "message/");
        if (leaf && item.contentId.size != 0)
            addPart(&parts, item, i, false);
    }
    setParts(mail, &parts, remote);
    loadHtml(mail, items[part]);
}

uint32_t prHtmlMailBlockedCount(const PrHtmlMail* mail) {
    PrHtmlMail* held = const_cast<PrHtmlMail*>(mail);
    prMutexLock(&held->mutex);
    uint32_t blocked = held->blocked;
    prMutexUnlock(&held->mutex);
    return blocked;
}

bool prHtmlMailShowPart(PrHtmlMail* mail, const PrMimeMessage* message, uint32_t index) {
    const PrMimePart& part = prMimeMessageParts(message)[index];
    PrStringView type = part.type;
    bool image = prStringStartsWith(type, "image/");
    bool media = prStringStartsWith(type, "video/") || prStringStartsWith(type, "audio/");
    PrTextBuffer source = {};
    if (image) {
        prTextBufferAppend(&source, "<body style=\"margin:0;display:grid;place-items:center;min-height:100vh\">"
            "<img style=\"max-width:100%;height:auto\" src=\"part:");
    } else if (media) {
        prTextBufferAppend(&source, "<body style=\"margin:0\"><video controls style=\"width:100%\" src=\"part:");
    } else if (type == "text/html") {
        RawArray<HtmlMailPart> none;
        setParts(mail, &none, PrHtmlMailRemote_Block);
        loadHtml(mail, part);
        return true;
    } else if (prStringStartsWith(type, "text/")) {
        prMimePartText(&part, &source);
    } else {
        prHtmlMailClear(mail);
        return false;
    }
    RawArray<HtmlMailPart> parts;
    if (image || media) {
        prTextBufferAppendU64(&source, index, 10);
        prTextBufferAppend(&source, "\"></body>");
        addPart(&parts, part, index, true);
    }
    setParts(mail, &parts, PrHtmlMailRemote_Block);
    bool html = image || media;
    load(mail, prTextBufferView(&source), html ? "text/html; charset=utf-8" : "text/plain; charset=utf-8");
    prTextBufferReset(&source);
    return true;
}

void prHtmlMailClear(PrHtmlMail* mail) {
    RawArray<HtmlMailPart> parts;
    setParts(mail, &parts, PrHtmlMailRemote_Block);
    load(mail, "", "text/html; charset=utf-8");
}
