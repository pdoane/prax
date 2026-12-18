// Tests mail pages: a message's parts answer its cid: and part: URLs, remote content loads only where the host allows
// it, and links that the user follows go to the host.

#include "pr/compress_select.h"
#include "pr/css.h"
#include "pr/html.h"
#include "pr/html_mail.h"
#include "pr/image_select.h"
#include "pr/mime_message.h"

#include "html/tests/support/html_test_fetch.h"
#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

// A one-pixel opaque PNG, base64-encoded as in a message part.
constexpr PrStringView kPixelBase64 =
    "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==";

String messageText();

// A mail page over a test fetcher, which records the requests that reach it and answers each with a style sheet, and
// the links that the page reports as followed.
struct MailPage {
    TestFetcher web{manualClock()};
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    PrDomAgent* agent = prDomAgentCreate(manualClock(), nullptr);
    Array<String> fetched;
    Array<String> followed;
    PrHtmlMail* mail = nullptr;

    MailPage() {
        PrHtmlHost host = prHtmlHostDefault(manualClock());
        host.agent = agent;
        host.fetcher = web.fetcher;
        host.images = images;
        host.compress = compress;
        PrHtmlMailDesc desc{.host = host, .net = web.net, .follow = follow, .followContext = this};
        mail = prHtmlMailCreate(&desc);
        web.answer = [this](PrFetchInterceptRequest* request) {
            CHECK(request->desc.credentials == PrFetchCredentials_Omit);
            CHECK(request->desc.referrer.isNull());
            fetched.push(TestFetcher::urlOf(request));
            web.respondTo(request, "p { margin: 0 }", 200, "text/css");
        };
    }

    ~MailPage() {
        prHtmlMailDestroy(mail);
        prDomAgentDestroy(agent);
        prImageCodecSetDestroy(images);
        prCompressCodecSetDestroy(compress);
    }

    static void follow(void* PR_NULLABLE context, PrStringView url) {
        static_cast<MailPage*>(context)->followed.push(String(url));
    }

    // Shows the HTML part of `text`, by default the message of messageText, with its remote content as `remote` says,
    // and settles the page.
    void show(PrHtmlMailRemote remote, PrStringView text = {}) {
        String held = text.isNull() ? messageText() : String(text);
        PrMimeMessage* message = prMimeMessageCreate(held);
        prHtmlMailShow(mail, message, prMimeMessageFindText(message, "text/html"), remote);
        // Once shown, the page reads nothing more from the message.
        prMimeMessageDestroy(message);
        web.settle(agent);
    }

    PrDomNode* root() {
        return prDomDocumentAsNode(prHtmlWindowDocument(prHtmlPageWindow(prHtmlMailPage(mail))));
    }

    PrHtmlImageElement* PR_NULLABLE image(PrStringView id) {
        PrDomElement* element = prDomNodeGetElementById(root(), id);
        if (element == nullptr)
            return nullptr;
        return prHtmlImageElementQuery(prDomNodeAsEventTarget(prDomElementAsNode(element)));
    }
};

// A message with two parts: an HTML part that shows the image part by its Content-ID, along with a remote image, a
// remote style sheet, a remote iframe and a link, and the image part itself.
String messageText() {
    return format("Content-Type: multipart/related; boundary=b\r\n\r\n"
        "--b\r\n"
        "Content-Type: text/html; charset=utf-8\r\n\r\n"
        "<link rel=stylesheet href=https://example.com/style.css>"
        "<img id=logo src=\"cid:logo%40example.com\"><img id=remote src=https://example.com/track.png>"
        "<iframe src=https://example.com/frame.html></iframe><a id=offer href=https://example.com/offer>offer</a>\r\n"
        "--b\r\n"
        "Content-Type: image/png\r\n"
        "Content-ID: <logo@example.com>\r\n"
        "Content-Transfer-Encoding: base64\r\n\r\n"
        "{}\r\n"
        "--b--\r\n", kPixelBase64);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("html mail");

TEST_CASE("a page of mail answers cid: URLs from the message, and loads remote content where the host allows it") {
    MailPage page;
    page.show(PrHtmlMailRemote_Load);
    PrHtmlImageElement* logo = page.image("logo");
    REQUIRE(logo != nullptr);
    CHECK(prHtmlImageElementComplete(logo));
    CHECK(prHtmlImageElementNaturalWidth(logo) == 1);
    // The remote image and style sheet reach the network, without credentials or a referrer, and the parts do not. The
    // iframe's document loads nothing, and is no link that the user followed.
    CHECK(page.fetched.contains(String("https://example.com/track.png")));
    CHECK(page.fetched.contains(String("https://example.com/style.css")));
    CHECK(!page.fetched.contains(String("https://example.com/frame.html")));
    CHECK(!page.fetched.contains(String("cid:logo%40example.com")));
    CHECK(page.followed.isEmpty());
    CHECK(prHtmlMailBlockedCount(page.mail) == 0);
}

TEST_CASE("a page of mail answers cid: URLs of its leaf parts, whatever Content-IDs the parts around them claim") {
    MailPage page;
    String text = format("Content-Type: multipart/mixed; boundary=a\r\n"
        "Content-ID: <outer@example.com>\r\n\r\n"
        "--a\r\n"
        "Content-Type: multipart/related; boundary=b\r\n"
        "Content-ID: <inner@example.com>\r\n\r\n"
        "--b\r\n"
        "Content-Type: text/html; charset=utf-8\r\n\r\n"
        "<img id=logo src=\"cid:logo%40example.com\"><img id=inner src=\"cid:inner%40example.com\">"
        "<img id=upper src=\"cid:LOGO%40example.com\">\r\n"
        "--b\r\n"
        "Content-Type: image/png\r\n"
        "Content-ID: <logo@example.com>\r\n"
        "Content-Transfer-Encoding: base64\r\n\r\n"
        "{}\r\n"
        "--b--\r\n"
        "--a--\r\n", kPixelBase64);
    page.show(PrHtmlMailRemote_Block, text);
    CHECK(prHtmlImageElementNaturalWidth(page.image("logo")) == 1);
    CHECK(prHtmlImageElementNaturalWidth(page.image("inner")) == 0);
    // A Content-ID is matched as it is written: one that differs in case names another part.
    CHECK(prHtmlImageElementNaturalWidth(page.image("upper")) == 0);
    CHECK(page.fetched.isEmpty());
}

TEST_CASE("a page of mail blocks remote content where the host does not allow it, and counts what it blocks") {
    MailPage page;
    page.show(PrHtmlMailRemote_Block);
    CHECK(prHtmlImageElementNaturalWidth(page.image("logo")) == 1);
    CHECK(page.fetched.isEmpty());
    CHECK(prHtmlMailBlockedCount(page.mail) == 2);
    CHECK(page.followed.isEmpty());
    // Showing another message counts again.
    page.show(PrHtmlMailRemote_Load);
    CHECK(prHtmlMailBlockedCount(page.mail) == 0);
}

TEST_CASE("a link that the user follows from a page of mail goes to its host, and the page stays") {
    MailPage page;
    page.show(PrHtmlMailRemote_Block);
    PrDomElement* offer = prDomNodeGetElementById(page.root(), "offer");
    REQUIRE(offer != nullptr);
    prHtmlElementClick(prHtmlElementQuery(prDomNodeAsEventTarget(prDomElementAsNode(offer))));
    page.web.settle(page.agent);
    REQUIRE(page.followed.count() == 1);
    CHECK(page.followed[0] == "https://example.com/offer");
    CHECK(page.fetched.isEmpty());
    CHECK(page.image("logo") != nullptr);
}

TEST_CASE("a link of a page of mail that opens a new window goes to its host, unless its scheme is not a web one") {
    MailPage page;
    auto click = [&](PrStringView href) {
        String text = format("Content-Type: text/html\r\n\r\n<a id=link target=_blank href=\"{}\">x</a>\r\n", href);
        page.show(PrHtmlMailRemote_Block, text.view());
        PrDomElement* link = prDomNodeGetElementById(page.root(), "link");
        REQUIRE(link != nullptr);
        prHtmlElementClick(prHtmlElementQuery(prDomNodeAsEventTarget(prDomElementAsNode(link))));
        page.web.settle(page.agent);
    };
    click("https://example.com/offer");
    click("file:///etc/passwd");
    click("smb://example.com/share");
    REQUIRE(page.followed.count() == 1);
    CHECK(page.followed[0] == "https://example.com/offer");
}

TEST_CASE("a link in a frame of a frame of a page of mail that opens a new window goes to its host too") {
    MailPage page;
    // An iframe whose document holds an iframe whose document holds the link.
    page.show(PrHtmlMailRemote_Block, "Content-Type: text/html\r\n\r\n<iframe id=outer srcdoc=\"<iframe id=inner "
        "srcdoc='<a id=link target=_blank href=https://example.com/deep>x</a>'></iframe>\"></iframe>\r\n");
    page.web.settle(page.agent);
    auto frameDocument = [](PrDomNode* root, const char* id) -> PrDomNode* {
        PrDomElement* frame = prDomNodeGetElementById(root, id);
        if (frame == nullptr)
            return nullptr;
        PrDomDocument* document =
            prHtmlElementContentDocument(prHtmlElementQuery(prDomNodeAsEventTarget(prDomElementAsNode(frame))));
        return document != nullptr ? prDomDocumentAsNode(document) : nullptr;
    };
    PrDomNode* outer = frameDocument(page.root(), "outer");
    REQUIRE(outer != nullptr);
    PrDomNode* inner = frameDocument(outer, "inner");
    REQUIRE(inner != nullptr);
    PrDomElement* link = prDomNodeGetElementById(inner, "link");
    REQUIRE(link != nullptr);
    prHtmlElementClick(prHtmlElementQuery(prDomNodeAsEventTarget(prDomElementAsNode(link))));
    page.web.settle(page.agent);
    REQUIRE(page.followed.count() == 1);
    CHECK(page.followed[0] == "https://example.com/deep");
}

TEST_CASE("a page of mail shows a part alone, an image in a page of its own, and nothing for a part it cannot show") {
    MailPage page;
    String text = messageText();
    PrMimeMessage* message = prMimeMessageCreate(text);
    REQUIRE(prHtmlMailShowPart(page.mail, message, 2));
    CHECK_FALSE(prHtmlMailShowPart(page.mail, message, 0));
    REQUIRE(prHtmlMailShowPart(page.mail, message, 2));
    prMimeMessageDestroy(message);
    page.web.settle(page.agent);
    PrDomElement* shown = nullptr;
    REQUIRE(prCssNodeQuerySelector(page.root(), "img", &shown) == PrStatus_Ok);
    REQUIRE(shown != nullptr);
    PrHtmlImageElement* image = prHtmlImageElementQuery(prDomNodeAsEventTarget(prDomElementAsNode(shown)));
    REQUIRE(image != nullptr);
    CHECK(prHtmlImageElementNaturalWidth(image) == 1);
    CHECK(page.fetched.isEmpty());
    CHECK(prHtmlMailBlockedCount(page.mail) == 0);

    prHtmlMailClear(page.mail);
    page.web.settle(page.agent);
    shown = nullptr;
    REQUIRE(prCssNodeQuerySelector(page.root(), "img", &shown) == PrStatus_Ok);
    CHECK(shown == nullptr);
}

TEST_CASE("a mail page reads an HTML part in the charset that its Content-Type names, or else that its bytes declare") {
    MailPage page;
    auto bodyText = [&]() {
        PrDomElement* body = prDomNodeGetElementById(page.root(), "text");
        REQUIRE(body != nullptr);
        PrRawString content = prDomNodeTextContent(prDomElementAsNode(body));
        String text(prRawStringView(&content));
        prRawStringReset(&content);
        return text;
    };
    // windows-1252 E9 is e with an acute accent.
    page.show(PrHtmlMailRemote_Block, "Content-Type: text/html\r\n\r\n"
        "<meta charset=windows-1252><p id=text>caf\xE9</p>\r\n");
    CHECK(bodyText() == "caf\xC3\xA9");
    page.show(PrHtmlMailRemote_Block, "Content-Type: text/html; charset=windows-1252\r\n\r\n<p id=text>caf\xE9</p>\r\n");
    CHECK(bodyText() == "caf\xC3\xA9");
    // Without either, it is UTF-8.
    page.show(PrHtmlMailRemote_Block, "Content-Type: text/html\r\n\r\n<p id=text>caf\xC3\xA9</p>\r\n");
    CHECK(bodyText() == "caf\xC3\xA9");
}

TEST_SUITE_END();
