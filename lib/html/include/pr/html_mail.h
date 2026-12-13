// Mail pages: an HTML page that displays an email message (pr/mime_message.h), as a mail client would.
//
// The page runs no script, so only the user navigates it. Its fetcher answers URLs that refer to the message's parts: a
// cid: URL names a part by its Content-ID (RFC 2392), and a part: URL names a part by its index, which is how a part
// shown alone is loaded. A message's remote content, its images, style sheets, fonts and media at http: and https:
// URLs, loads through the host's fetcher only where the host allows it for the message (PrHtmlMailRemote), without
// credentials or a referrer, so that it learns nothing about the user beyond the request itself. Every other request is
// refused, so an iframe's document, an object, or a script loads nothing. The page never leaves the message: a link
// that the user follows to an http:, https: or mailto: URL goes to the host, which opens it elsewhere. A form that the
// message holds submits nothing, anywhere, so that what the user types into it leaves the machine only if they send it
// in a reply.
//
// Threads. The page runs on the agent that the host provides, and its fetcher on the loop of the host's network. Call
// the functions on the agent's thread, unless one says otherwise. The host's follow function is called on the agent's
// thread.

#pragma once

#include "pr/base.h"
#include "pr/html_page.h"
#include "pr/mime_message.h"
#include "pr/net.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A page of mail.
typedef struct PrHtmlMail PrHtmlMail;

// Whether a shown message's remote content loads.
enum {
    PrHtmlMailRemote_Block,     // it loads nothing, and the page counts what it blocks (prHtmlMailBlockedCount)
    PrHtmlMailRemote_Load,      // it loads through the host's fetcher, if the host has one
};
typedef uint8_t PrHtmlMailRemote;

// Called on the agent's thread with an http:, https: or mailto: URL of a link that the user followed, in the page or in
// one of its frames, or that would open a new window, for the host to open elsewhere, as in the user's browser. A link
// of any other scheme opens nowhere. The URL is valid only during the call.
typedef void (*PrHtmlMailFollowFn)(void* PR_NULLABLE context, PrStringView url);

// What a mail page runs on, and the host's decisions.
typedef struct PrHtmlMailDesc {
    // The page's host. Its fetcher receives the remote content that the page loads, or is null to load none. The page
    // replaces it with its own fetcher, and replaces its script hooks, `frame` and `openWindow`: it runs no script, its
    // frames load through its fetcher, and a link that would open a window goes to `follow` as any other link does.
    PrHtmlHost host;

    PrNet* net;                         // runs the page's fetcher and the host's fetcher, if any, on its loop
    PrHtmlMailFollowFn PR_NULLABLE follow;
    void* PR_NULLABLE followContext;
} PrHtmlMailDesc;

// Creates a mail page, which is empty until a message is shown.
PrHtmlMail* prHtmlMailCreate(const PrHtmlMailDesc* desc);

// Destroys the page, then destroys its fetcher on the network's loop and waits for that to finish.
void prHtmlMailDestroy(PrHtmlMail* PR_NULLABLE mail);

// Returns the HTML page, which the host presents (pr/html_view.h).
PrHtmlPage* prHtmlMailPage(PrHtmlMail* mail);

// Shows the HTML part at index `part` of `message`, with the message's parts answering its cid: URLs, and loads its
// remote content as `remote` says. The part is decoded from its transfer encoding, and then from the charset of its
// byte order mark, or else the one that its Content-Type names, or else the one that a meta element of its own
// declares, or else UTF-8 (html/#encoding-sniffing-algorithm). The call copies the parts that it needs, so the message
// may be destroyed once it returns.
void prHtmlMailShow(PrHtmlMail* mail, const PrMimeMessage* message, uint32_t part, PrHtmlMailRemote remote);

// Returns the number of requests for remote content that the page blocked since it last showed a message. May be called
// from any thread.
uint32_t prHtmlMailBlockedCount(const PrHtmlMail* mail);

// Shows the part at `index` of `message` by itself, as when viewing an attachment: an image or a video on a page of its
// own, HTML as a page, and other text as plain text. Remote content is blocked. Returns false and shows nothing if the
// page cannot show the part's type. The call copies the part, so the message may be destroyed once it returns.
bool prHtmlMailShowPart(PrHtmlMail* mail, const PrMimeMessage* message, uint32_t index);

// Clears the page.
void prHtmlMailClear(PrHtmlMail* mail);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
