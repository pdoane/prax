// Pages as sources (source_html.h).

#include "tools/viewer/source_html.h"

#include "pr/callback.h"
#include "pr/compress.h"
#include "pr/compress_select.h"
#include "pr/css_presentation.h"
#include "pr/css_view.h"
#include "pr/dom.h"
#include "pr/fetch.h"
#include "pr/fetch_select.h"
#include "pr/file.h"
#include "pr/font_set.h"
#include "pr/html.h"
#include "pr/html_js.h"
#include "pr/html_page.h"
#include "pr/html_print.h"
#include "pr/html_semantics.h"
#include "pr/html_storage.h"
#include "pr/html_view.h"
#include "pr/http.h"
#include "pr/http_select.h"
#include "pr/image.h"
#include "pr/image_select.h"
#include "pr/layout_compositor.h"
#include "pr/layout_page.h"
#include "pr/layout_query.h"
#include "pr/net.h"
#include "pr/net_select.h"
#include "pr/storage.h"
#include "pr/storage_memory.h"
#include "pr/time.h"
#include "pr/time_zone.h"
#include "pr/time_zones.h"
#include "pr/tls.h"
#include "pr/tls_select.h"

#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_files.h"
#include "tools/harness/harness_resources.h"
#include "tools/shell/capture_fetcher.h"
#include "tools/shell/document_files.h"
#include "tools/suite/suite_render.h"
#include "tools/viewer/documents.h"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace viewer {

using namespace harness;
using namespace pr;

namespace fs = std::filesystem;

// A page as a browser shows it, with what it alone uses: its fonts, its network, its event loop and script engine, its
// storage and session history, and the view that presents it through its compositor.
struct HtmlSource {
    fs::path path;
    Media media = Media_Screen;
    PrTextShaper* shaper = nullptr;
    PrFontSet* fonts = nullptr;
    PrTextFont* font = nullptr;
    PrCompressCodecSet* compress = nullptr;
    PrImageCodecSet* images = nullptr;
    PrDrawRenderer* PR_NULLABLE renderer = nullptr;
    PageRenderers pages;
    PrTextureCache* PR_NULLABLE textures = nullptr;
    PrNet* net = nullptr;
    PrTls* tls = nullptr;
    PrHttp* http = nullptr;
    PrStorage* cache = nullptr;
    PrFetchNetwork* network = nullptr;
    page_host::Captures captures;       // what the page's capture answers, if it has one
    PrFetchNetwork* fetcher = nullptr;  // the network's fetcher, with the capture in front of it
    PrHtmlStorageProvider* localStorage = nullptr;
    PrHtmlStorageProvider* sessionStorage = nullptr;
    PrDomAgent* agent = nullptr;

    PrHtmlJsEngine* engine = nullptr;
    PrHtmlSessionHistory* history = nullptr;
    PrHtmlPage* PR_NULLABLE page = nullptr;
    PrLayoutCompositor* compositor = nullptr;
    PrLayoutPlayer* player = prLayoutPlayerCreate(); // plays the compositor's frames that draws show
    PrHtmlView* PR_NULLABLE view = nullptr;

    // A page printed afresh has a print job, which holds its page, in place of a page and a view.
    PrHtmlPrintJob* PR_NULLABLE job = nullptr;

    // The draws in a row that showed the document loaded, with nothing of it left to show. A draw's render shows once
    // the next draw starts, since a pane renders again only once its last render was taken.
    uint32_t loadedDraws = 0;

    HtmlSource() = default;
    HtmlSource(const HtmlSource&) = delete;
    HtmlSource& operator=(const HtmlSource&) = delete;
    ~HtmlSource();
};

namespace {

constexpr const char* kThirdParty = PR_THIRD_PARTY_DIR;

// How long the page's event loop runs in a frame, in milliseconds.
constexpr double kTaskBudget = 8;

// The most that the page's HTTP cache holds.
constexpr uint64_t kCacheBytes = uint64_t(64) << 20;

// The app whose clock the pages run on, and which their event loops wake, or null for none (htmlUseApp).
PrApp* PR_NULLABLE wokenApp = nullptr;

// Returns the clock that the pages, their fetches and their compositors run on: the app's, or else the system's.
const PrClock* pagesClock() {
    return wokenApp != nullptr ? prAppClock(wokenApp) : systemClock();
}

// The ports of WPT's server and of the third-party server, or zero without one.
uint16_t wptHttp = 0;
uint16_t thirdPartyHttp = 0;

fs::path wptCheckout() {
    return fs::path(kThirdParty) / "wpt";
}

// Returns the path of `path` relative to `directory`, or empty if it is outside the directory.
fs::path relativeTo(const fs::path& path, const fs::path& directory) {
    fs::path relative = fs::absolute(path).lexically_normal().lexically_relative(
        fs::absolute(directory).lexically_normal());
    if (relative.empty() || *relative.begin() == "..")
        return {};
    return relative;
}

// Returns `query` as the query of a URL: empty, or with its `?`.
std::string querySuffix(const std::string& query) {
    return query.empty() ? std::string() : "?" + query;
}

// Returns the URL that WPT's server serves the page at `path` at, or empty if the page is outside the checkout or no
// server serves it.
std::string wptUrlOf(const fs::path& path, const std::string& query) {
    fs::path relative = relativeTo(path, wptCheckout());
    if (!wptServed() || relative.empty())
        return {};
    return "http://127.0.0.1:" + std::to_string(wptHttp) + "/" + relative.generic_string() + querySuffix(query);
}

// Returns the URL that the third-party server serves the page at `path` at, or empty if the page is outside
// third_party, is WPT's, or no server serves it.
std::string thirdPartyUrlOf(const fs::path& path, const std::string& query) {
    fs::path relative = relativeTo(path, kThirdParty);
    if (!thirdPartyServed() || relative.empty() || !relativeTo(path, wptCheckout()).empty())
        return {};
    return "http://127.0.0.1:" + std::to_string(thirdPartyHttp) + "/" + queryEscaped(relative.generic_string()) +
        querySuffix(query);
}

void printConsole(void* PR_NULLABLE, PrJsRealm*, PrHtmlJsConsoleLevel, uint32_t depth, PrStringView text) {
    for (uint32_t i = 0; i < depth; ++i)
        std::fputs("  ", stderr);
    std::fprintf(stderr, "%.*s\n", int(text.size), text.data);
}

void printReport(void* PR_NULLABLE, PrJsRealm*, PrStringView text) {
    std::fprintf(stderr, "%.*s\n", int(text.size), text.data);
}

// Returns the host of the page, before the script engine takes it. An iframe's page has the same host.
PrHtmlHost pageHost(HtmlSource& html) {
    PrHtmlHost host = prHtmlHostDefault(nullptr);
    host.context = &html;
    host.fetcher = html.fetcher;
    host.frame = [](void* PR_NULLABLE context, PrHtmlPage*, PrHtmlHost* child) {
        *child = pageHost(*static_cast<HtmlSource*>(context));
    };
    host.agent = html.agent;
    host.font = html.font;
    host.shaper = html.shaper;
    host.images = html.images;
    host.renderer = html.pages.content;
    host.rasterizer = html.pages.rasterizer;
    host.rasterizerTextures = html.pages.rasterizerTextures;
    host.textures = html.textures;
    host.compress = html.compress;
    host.localStorage = html.localStorage;
    host.sessionStorage = html.sessionStorage;
    host.sessionHistory = html.history;
    return host;
}

// Lays the view out for its media: as pages on US letter paper for print, a page gap apart, or continuously.
void setMedia(HtmlSource& html) {
    PrLayoutPageBox paper = prLayoutPageBoxDefault();
    prHtmlViewSetPaged(html.view, html.media == Media_Print ? &paper : nullptr, kPageGap);
}

// The system's time zone, as the woken app's platform names it, or UTC where it names none of the database's or there
// is no app.
PrTimeZone systemTimeZone() {
    PrTextBuffer name = {};
    if (wokenApp != nullptr)
        prAppTimeZone(wokenApp, &name);
    PrTimeZone zone = prTimeZoneFromName(prTextBufferView(&name), nullptr);
    prTextBufferReset(&name);
    return zone != kPrTimeZoneMissing ? zone : PrTimeZone(PrTimeZone_UTC);
}

// Makes what the page that `load` describes uses besides its page and its view: its fonts, its network, its event loop
// and script engine, its storage and session history. Writes the URL that the page loads from to `url`. Returns null if
// the page's capture cannot be read.
std::shared_ptr<HtmlSource> openHtml(const HtmlLoad& load, Media media, std::string* url) {
    *url = wptUrlOf(load.path, load.query);
    if (url->empty())
        *url = thirdPartyUrlOf(load.path, load.query);
    if (url->empty())
        *url = fileUrl(load.path) + querySuffix(load.query);
    std::shared_ptr<HtmlSource> html = std::make_shared<HtmlSource>();
    HtmlSource& h = *html;
    h.path = load.path;
    h.media = media;
    h.shaper = load.shaper;
    h.renderer = load.renderer;
    h.pages = load.pages;
    h.textures = load.textures;

    // The viewer's fonts, with the suite's fonts, and Ahem, which WPT requires a browser to have installed.
    h.fonts = prFontSetCreate(nullptr);
    installViewerFonts(h.fonts);
    if (!load.settings.empty())
        suite::suiteRenderReadFonts(h.fonts, load.settings.string(), fs::path(kThirdParty).parent_path().string());
    if (!relativeTo(load.path, wptCheckout()).empty()) {
        std::string ahem = (wptCheckout() / "fonts" / "Ahem.ttf").string();
        const PrBlob* blob = prFileOpen(systemFiles(), ahem);
        const PrFont* face = nullptr;
        if (blob != nullptr && prFontCreate(blob, 0, nullptr, &face) == PrStatus_Ok) {
            PrFontFaceDescriptor descriptor = prFontFaceDescriptorDefault();
            prFontSetAdd(h.fonts, &descriptor, face);
            prFontRelease(face);
        }
        prBlobRelease(blob);
    }
    prFontSetSetHinting(h.fonts, load.hinting, load.hinter);
    PrTextFontDesc fontDesc{.set = h.fonts, .style = prFontStyleDefault()};
    h.font = prTextFontCreate(&fontDesc);
    h.compress = prCompressCodecSetCreateDefault();
    h.images = prImageCodecSetCreateDefault(h.compress);

    h.net = prNetCreate(PrNetBackend_Default, systemClock());
    h.tls = prTlsCreate(PrTlsBackend_Default, h.net);
    PrHttpDesc http{.net = h.net, .tls = h.tls};
    h.http = prHttpCreate(PrHttpBackend_Default, &http);
    h.cache = prStorageMemoryCreate(kCacheBytes, PrStorageEviction_LeastRecentlyUsed, systemClock());
    PrFetchNetworkDesc fetch{
        .net = h.net,
        .clock = pagesClock(),
        .http = h.http,
        .fs = systemFiles(),
        .compress = h.compress,
        .cache = h.cache,
    };
    h.network = prFetchNetworkCreate(PrFetchNetworkBackend_Default, &fetch);
    h.fetcher = h.network;
    std::string captured;
    if (!load.capture.empty()) {
        if (!h.captures.add(load.capture, &captured))
            return nullptr;
        h.fetcher = h.captures.fetcher(h.net, h.network);
    }
    PrHtmlStorageProviderDesc storage{.quotaBytes = kPrHtmlStorageQuotaBytes};
    h.localStorage = prHtmlStorageProviderCreate(&storage);
    h.sessionStorage = prHtmlStorageProviderCreate(&storage);
    h.agent = prDomAgentCreate(pagesClock(), nullptr);
    // The viewer calls a source from its own thread and from its panes' threads, one at a time, as a heap allows.
    PrHtmlJsEngineDesc engine{.clock = pagesClock(), .report = printReport, .console = printConsole};
    h.engine = prHtmlJsEngineCreate(&engine);
    prHtmlJsEngineSetTimeZone(h.engine, systemTimeZone());
    h.history = prHtmlSessionHistoryCreate();
    return html;
}

// What a print waits on: a task that another thread posted to the page's agent, and the job's readiness.
struct PrintWait {
    std::mutex mutex;
    std::condition_variable woken;
    bool posted = false;
    bool ready = false;
    PrStatus status = PrStatus_Ok;
};

} // namespace

HtmlSource::~HtmlSource() {
    // A print job goes as a browser's tab cancels its print, before the page's script engine.
    prHtmlPrintJobDestroy(job);
    // The engine goes before the page, since its objects' finalizers reach the page's window.
    prHtmlViewDestroy(view);
    prLayoutCompositorDestroy(compositor);
    prLayoutPlayerDestroy(player);
    prHtmlJsEngineDestroy(engine);
    prHtmlPageDestroy(page);
    prHtmlSessionHistoryDestroy(history);
    prDomAgentSetWake(agent, nullptr, nullptr);
    prDomAgentDestroy(agent);
    // The fetcher and HTTP run on the network's loop, and are freed there, after the cancels of the page's fetches.
    if (net != nullptr) {
        auto destroyOnLoop = [&] {
            if (fetcher != network)
                prFetchNetworkDestroy(fetcher);
            prFetchNetworkDestroy(network);
            prHttpDestroy(http);
        };
        prNetPostBlocking(net, PR_SCOPED_CALLBACK(destroyOnLoop));
    }
    prTlsDestroy(tls);
    prNetDestroy(net);
    prStorageDestroy(cache);
    prHtmlStorageProviderDestroy(localStorage);
    prHtmlStorageProviderDestroy(sessionStorage);
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);
    prTextFontRelease(font);
    prFontSetDestroy(fonts);
}

void htmlUseApp(PrApp* app) {
    wokenApp = app;
}

void serveWptFrom(uint16_t http) {
    wptHttp = http;
}

bool wptServed() {
    return wptHttp != 0;
}

void serveThirdPartyFrom(uint16_t http) {
    thirdPartyHttp = http;
}

bool thirdPartyServed() {
    return thirdPartyHttp != 0;
}

std::string htmlBrowserUrl(const fs::path& path, const std::string& query) {
    std::string url = thirdPartyUrlOf(path, query);
    return url.empty() ? fileUrl(path) + querySuffix(query) : url;
}

std::shared_ptr<HtmlSource> loadHtml(const HtmlLoad& load, Media media, LoadFailure* failure) {
    std::string url;
    std::shared_ptr<HtmlSource> html = openHtml(load, media, &url);
    if (html == nullptr) {
        *failure = LoadFailure{PrStatus_Io, "Its capture cannot be read."};
        return nullptr;
    }
    HtmlSource& h = *html;
    // A task that another thread posts, as the network's responses are, wakes the app, whose next frame runs it.
    if (wokenApp != nullptr)
        prDomAgentSetWake(h.agent, [](void* PR_NULLABLE context) { prAppWake(static_cast<PrApp*>(context)); }, wokenApp);
    PrHtmlHost host = pageHost(h);
    PrHtmlHost scripted = prHtmlJsEngineHost(h.engine, &host, load.scripts);
    h.page = prHtmlPageCreate(&scripted);
    PrLayoutCompositorDesc compositor{.clock = pagesClock()};
    h.compositor = prLayoutCompositorCreate(&compositor);
    PrHtmlViewDesc view{.page = h.page, .compositor = h.compositor};
    h.view = prHtmlViewCreate(&view);
    setMedia(h);
    PrStatus status = prHtmlPageNavigate(h.page, url);
    if (status != PrStatus_Ok) {
        *failure = LoadFailure{status, "Cannot load " + url + "."};
        return nullptr;
    }
    return html;
}

PrStatus printHtml(const HtmlLoad& load, PrDrawWriter* writer, PrDrawWriterWriteFn write, void* PR_NULLABLE context,
        const std::atomic<bool>* PR_NULLABLE stop, double timeout, std::mutex* PR_NULLABLE writing) {
    // The wait outlives the page, whose agent and job call into it until they go.
    PrintWait wait;
    std::string url;
    std::shared_ptr<HtmlSource> html = openHtml(load, Media_Print, &url);
    if (html == nullptr) {
        std::fprintf(stderr, "%s: cannot read its capture\n", load.path.string().c_str());
        return PrStatus_Io;
    }
    HtmlSource& h = *html;
    prDomAgentSetWake(h.agent, [](void* PR_NULLABLE context) {
        PrintWait& w = *static_cast<PrintWait*>(context);
        std::lock_guard<std::mutex> lock(w.mutex);
        w.posted = true;
        w.woken.notify_one();
    }, &wait);
    PrHtmlHost host = pageHost(h);
    PrHtmlHost scripted = prHtmlJsEngineHost(h.engine, &host, load.scripts);
    PrHtmlPrintJobDesc desc{
        .host = &scripted,
        .url = url,
        .paper = prLayoutPageBoxDefault(),
        .ready = [](void* PR_NULLABLE context, PrHtmlPrintJob*, PrStatus status) {
            PrintWait& w = *static_cast<PrintWait*>(context);
            std::lock_guard<std::mutex> lock(w.mutex);
            w.ready = true;
            w.status = status;
        },
        .readyContext = &wait,
    };
    PrStatus status = prHtmlPrintJobCreate(&desc, &h.job);
    if (status != PrStatus_Ok) {
        std::fprintf(stderr, "%s: cannot print %s\n", load.path.string().c_str(), url.c_str());
        return status;
    }
    // The page's event loop runs here until the job is ready, waiting between its tasks for what another thread posts
    // or for its next timer.
    PrClockTime deadline = prClockNow(systemClock()) + timeout;
    for (;;) {
        prDomAgentRun(h.agent, kTaskBudget);
        std::unique_lock<std::mutex> lock(wait.mutex);
        if (wait.ready)
            break;
        if (stop != nullptr && stop->load())
            return PrStatus_Cancelled;
        if (prClockNow(systemClock()) >= deadline) {
            std::fprintf(stderr, "%s: printed before it loaded, after %g ms\n", load.path.string().c_str(), timeout);
            break;
        }
        double delay = prDomAgentNextTaskDelay(h.agent);
        // A stop is noticed within a short while, as is a timer that is due.
        std::chrono::milliseconds most(delay < 0 || delay > 50 ? 50 : int64_t(delay));
        wait.woken.wait_for(lock, most, [&] { return wait.posted; });
        wait.posted = false;
    }
    if (wait.status != PrStatus_Ok) {
        std::fprintf(stderr, "%s: did not load, so it does not print\n", load.path.string().c_str());
        return wait.status;
    }
    std::unique_lock<std::mutex> held;
    if (writing != nullptr)
        held = std::unique_lock<std::mutex>(*writing);
    if (!prHtmlPrintJobWrite(h.job, writer, write, context)) {
        std::fprintf(stderr, "%s: no rendering to print\n", load.path.string().c_str());
        return PrStatus_InvalidState;
    }
    return PrStatus_Ok;
}

void htmlRun(HtmlSource& html) {
    prDomAgentRun(html.agent, kTaskBudget);
}

void drawHtml(HtmlSource& html, PrDrawRecorder* recorder, float width, float height, const PrAppDisplay& display,
        const PrAppUserPreferences& preferences) {
    prHtmlViewSetViewport(html.view, PrVec2{width, height});
    prHtmlViewSetDisplay(html.view, &display);
    prHtmlViewSetUserPreferences(html.view, &preferences);
    // A paged view lays its pages out in the boxes that the document's @page rules give once it resolves them, which it
    // does each time it is asked for its pages.
    if (html.media == Media_Print)
        prHtmlViewPageCount(html.view);
    prHtmlViewFlush(html.view);
    PrDrawPlay play{};
    prLayoutCompositorPlay(html.compositor, 0, prAffine2Identity(), html.player, &play);
    prDrawPlayRecord(recorder, &play);
    // A draw of the loaded document counts once nothing of it is left to show.
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(html.page));
    bool complete = !prHtmlPageIsNavigating(html.page) &&
        prHtmlDocumentReadyState(document) == PrHtmlDocumentReadyState_Complete &&
        !prHtmlViewOutput(html.view).wantsFrame && !prLayoutCompositorWantsFrame(html.compositor);
    html.loadedDraws = complete ? html.loadedDraws + 1 : 0;
}

void htmlInput(HtmlSource& html, const PrAppEvent& event) {
    prHtmlViewEvent(html.view, &event);
}

PrAppOutput htmlOutput(HtmlSource& html, PrClockTime time) {
    prHtmlViewSetTime(html.view, time);
    PrAppOutput output = prHtmlViewOutput(html.view);
    output.wantsFrame = output.wantsFrame || prLayoutCompositorWantsFrame(html.compositor);
    // A task of the event loop, and a scrollbar that fades, each want a frame at a known time.
    double delay = prDomAgentNextTaskDelay(html.agent);
    if (delay >= 0)
        output.frameTime = prClockTimeEarliest(output.frameTime, time + delay);
    output.frameTime = prClockTimeEarliest(output.frameTime, prLayoutCompositorFrameTime(html.compositor));
    return output;
}

PrVec2 htmlScroll(HtmlSource& html) {
    PrHtmlWindow* window = prHtmlPageWindow(html.page);
    return PrVec2{float(prHtmlWindowScrollX(window)), float(prHtmlWindowScrollY(window))};
}

void htmlScrollTo(HtmlSource& html, PrVec2 offset) {
    PrCssScrollToOptions options{.hasLeft = true, .hasTop = true, .left = double(offset.x), .top = double(offset.y)};
    prHtmlWindowScroll(prHtmlPageWindow(html.page), &options);
}

float htmlContentWidth(HtmlSource& html) {
    PrCssPresentation* presentation = prHtmlPagePresentation(html.page);
    PrLayoutScrollInfo info{};
    if (presentation == nullptr || !prLayoutNodeScrollInfo(prCssPresentationTree(presentation), kPrLayoutNodeNone, &info))
        return 0;
    return prLayoutUnitToPx(info.content.right - info.content.left);
}

void htmlSemantics(HtmlSource& html, PrSemanticTree* tree) {
    // The tree reads the document's layout, which a paged view lays out once it resolves its pages. Bringing it up to
    // date commits nothing to the compositor, so that reading the tree changes nothing that the page shows.
    if (html.media == Media_Print)
        prHtmlViewPageCount(html.view);
    else
        prHtmlViewPrepare(html.view);
    prHtmlSemanticsAppend(html.page, tree, kPrSemanticRoot, PrHtmlSemanticsFlag_Bounds);
}

bool htmlAct(HtmlSource& html, uint64_t key, PrSemanticActionFlags action, PrStringView value, PrClockTime time) {
    return prHtmlSemanticsAct(html.page, html.view, key, action, value, time);
}

void htmlSetWindow(HtmlSource& html, PrAppWindow* window) {
    prHtmlViewSetWindow(html.view, window);
}

bool htmlLoaded(HtmlSource& html) {
    return html.loadedDraws >= 2;
}

} // namespace viewer
