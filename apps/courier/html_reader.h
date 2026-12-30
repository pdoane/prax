// The reader for HTML messages: a mail page (pr/html_mail.h) in a slot of Courier's interface.
//
// The page loads remote content only for messages where the user allows it, and only the images, style sheets, fonts
// and media that display the message. For other messages, the reader blocks remote content and counts the blocked
// requests, so the user can choose to allow them. Followed links open in the user's browser. The page's agent runs on
// the window's thread when the owner runs it.

#pragma once

#include "pr/app.h"
#include "pr/clock.h"
#include "pr/compress.h"
#include "pr/fetch.h"
#include "pr/html_mail.h"
#include "pr/html_page.h"
#include "pr/image.h"
#include "pr/kit.h"
#include "pr/layout_compositor.h"
#include "pr/mime_message.h"
#include "pr/text.h"
#include "pr/text_font.h"
#include "pr/texture_cache.h"

PR_ASSUME_NONNULL_BEGIN

namespace courier {

using namespace pr;

// What a reader renders with. Each must outlive the reader.
struct HtmlReaderDesc {
    PrApp* PR_NULLABLE app = nullptr;               // woken when the page has work
    PrAppWindow* PR_NULLABLE window = nullptr;      // the window whose clipboard copies use
    const PrClock* clock = nullptr;                 // the page's clock, which outlives the reader
    PrTextFont* font = nullptr;                     // the page's default font
    PrTextShaper* shaper = nullptr;
    PrLayoutCompositor* compositor = nullptr;       // the compositor that presents the slot's content
    const PrImageCodecSet* PR_NULLABLE images = nullptr;
    PrTextureCache* PR_NULLABLE textures = nullptr;
    const PrCompressCodecSet* PR_NULLABLE compress = nullptr;

    // The fetcher for remote content that the user allows, or null to load none. The page fetches on the fetcher's
    // network's loop. A message's document has no origin to send as a referrer, and no credentials to send.
    PrFetchNetwork* PR_NULLABLE remote = nullptr;

    // Opens a link that the user followed, on the window's thread, or null to open none.
    void (*PR_NULLABLE follow)(void* PR_NULLABLE context, PrStringView url) = nullptr;
    void* PR_NULLABLE followContext = nullptr;
};

struct HtmlReader;

// Creates a reader, which is empty until a message is shown.
HtmlReader* htmlReaderCreate(const HtmlReaderDesc& desc);

// Destroys the reader, its page, and what the page runs on.
void htmlReaderDestroy(HtmlReader* PR_NULLABLE reader);

// Shows the HTML part at index `part` of `message` (prHtmlMailShow). The message's parts answer its cid: URLs. Remote
// content loads as `remote` says, through the reader's remote fetcher if it has one.
void htmlReaderShow(HtmlReader* reader, const PrMimeMessage* message, uint32_t part, PrHtmlMailRemote remote);

// Returns the number of remote content requests that the reader blocked since the message was shown, because the
// message was not allowed remote content.
uint32_t htmlReaderBlockedRequests(const HtmlReader* reader);

// Shows part `index` of `message` on its own, as when viewing an attachment: an image or video in its own page, HTML as
// a page, and other text as text. Returns false and shows nothing for any other type, which the page cannot display.
bool htmlReaderShowPart(HtmlReader* reader, const PrMimeMessage* message, uint32_t index);

// Clears the reader and releases the message.
void htmlReaderClear(HtmlReader* reader);

// Creates the slot that shows the page under `parent`, keyed by `key`, filling its parent. Sizes the page to the slot's
// last layout, passes the page's rendering to the compositor, and routes the round's input over the slot to the page.
PrLayoutNode htmlReaderPlace(HtmlReader* reader, PrKit* kit, PrLayoutNode parent, PrUiKey key);

// Runs the page's due tasks, among them those that open the links that the user followed (HtmlReaderDesc::app), and,
// for a reader without a remote fetcher, runs its fetches. Returns true if anything ran, so the caller can render a
// frame.
bool htmlReaderRun(HtmlReader* reader);

// Returns the page, so that a host, such as a test, can read its document.
PrHtmlPage* htmlReaderPage(HtmlReader* reader);

// Sets the display and the user preferences that the page uses.
void htmlReaderSetDisplay(HtmlReader* reader, const PrAppDisplay& display, const PrAppUserPreferences& preferences,
    PrAppPointers pointers);

} // namespace courier

PR_ASSUME_NONNULL_END
