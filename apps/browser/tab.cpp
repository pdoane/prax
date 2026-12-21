// Tabs: each tab's page on the page's thread, and what the window's thread asks of it.
//
// The window's thread never calls a page. It posts tasks to the agent (prDomAgentPost), which run on the page's thread
// in the order they were posted: a tab's opening first, its closing last. Input, frames and traversals go to the tab's
// view, which posts them itself.

#include "apps/browser/tab.h"

#include "pr/array.h"
#include "pr/assert.h"
#include "pr/css_presentation.h"
#include "pr/dom.h"
#include "pr/draw_writer_select.h"
#include "pr/html.h"
#include "pr/html_pdf.h"
#include "pr/html_print.h"
#include "pr/layout_page.h"
#include "pr/locale_id.h"
#include "pr/min_max.h"
#include "pr/print.h"
#include "pr/string.h"
#include "pr/texture_cache.h"
#include "pr/time.h"

#include "apps/browser/address.h"

namespace browser {

namespace {

// How long the page's thread runs the pages' due tasks at a time, in milliseconds, so that a long load renders as it
// goes.
constexpr double kTaskBudget = 8;

// The most closed tabs that can reopen.
constexpr size_t kMaxClosed = 20;

// ---------------------------------------------------------------------------------------------------------------------
// The page's thread

PrHtmlHost pageHost(Tab& tab);

// Gives the page of an iframe the host that its tab's page has.
void frameHost(void* context, PrHtmlPage*, PrHtmlHost* child) {
    *child = pageHost(*static_cast<Tab*>(context));
}

// Reports a link visited if the history holds the URL that it points to. A restyle calls it, on the page's thread or
// one of its workers.
PrDomHostState linkState(void* context, PrHtmlPage*, const PrDomElement* element, PrDomHostState wanted) {
    PrDomEventTarget* target = prDomNodeAsEventTarget(prDomElementAsNode(const_cast<PrDomElement*>(element)));
    bool hyperlink = prHtmlAnchorElementQuery(target) != nullptr || prHtmlAreaElementQuery(target) != nullptr;
    if ((wanted & PrDomHostState_Visited) == 0 || !hyperlink)
        return 0;
    const Browser& b = *static_cast<Tab*>(context)->browser;
    PrRawString url = prHtmlHyperlinkComponent(element, PrUrlComponent_Href);
    PrStringView view = prRawStringView(&url);
    bool visited = b.visitedUrls.contains(view);
    prRawStringReset(&url);
    return visited ? PrDomHostState_Visited : PrDomHostState(0);
}

PrHtmlPage* PR_NULLABLE openWindow(void* context, PrHtmlPage*, const PrHtmlWindowOpening* opening);
void closeWindow(void* context, PrHtmlPage*);

// Returns the host of a tab's page, before the script engine takes it. The tab's iframes share its session history.
PrHtmlHost pageHost(Tab& tab) {
    Browser& b = *tab.browser;
    PrHtmlHost host = prHtmlHostDefault(nullptr);
    host.context = &tab;
    host.fetcher = b.fetcher;
    host.frame = frameHost;
    host.openWindow = openWindow;
    host.closeWindow = closeWindow;
    host.elementState = linkState;
    host.agent = b.agent;
    host.font = b.font;
    host.shaper = b.shaper;
    host.images = b.images;
    host.media = b.media;
    host.mixer = b.mixer;
    host.renderer = b.content;
    host.textures = b.textures;
    host.rasterizer = b.rasterizer;
    host.rasterizerTextures = b.rasterizerTextures;
    host.compress = b.compress;
    host.localStorage = b.localStorage;
    host.sessionStorage = b.sessionStorage;
    host.sessionHistory = tab.history;
    return host;
}

PrHtmlHost printHost(Tab& tab);

// Gives the page of an iframe of a tab's print the host that the print's page has.
void printFrameHost(void* context, PrHtmlPage*, PrHtmlHost* child) {
    *child = printHost(*static_cast<Tab*>(context));
}

// Returns the host of a tab's print, before the script engine takes it: as the tab's page has, but presented by the
// prints' renderer in memory, with its images in that renderer's cache. The print is a page that nobody sees or hears,
// with a session history of its own, which opens no windows and plays no sound.
PrHtmlHost printHost(Tab& tab) {
    Browser& b = *tab.browser;
    PrHtmlHost host = pageHost(tab);
    host.frame = printFrameHost;
    host.openWindow = nullptr;
    host.closeWindow = nullptr;
    host.mixer = nullptr;
    host.renderer = b.printRenderer;
    host.textures = b.printTextures;
    host.sessionHistory = nullptr;
    return host;
}

PrHtmlVisibility visibilityOf(bool shown) {
    return shown ? PrHtmlVisibility_Visible : PrHtmlVisibility_Hidden;
}

void navigate(Tab& tab, const String& url) {
    tab.pending = url;
    tab.loadStarted = prClockNow(tab.browser->clock);
    if (prHtmlPageNavigate(tab.page, url) != PrStatus_Ok)
        printError("browser: cannot navigate to {}\n", url);
}

// Returns a new tab, which shows `url` once its page opens, or the start page if `url` is empty.
Tab* newTab(Browser& b, PrStringView url) {
    Tab* tab = new Tab;
    tab->browser = &b;
    tab->id = b.tabIds.fetchAddRelaxed(1) + 1;
    tab->view.store(nullptr);
    tab->shown.store(false);
    prMutexInit(&tab->mutex);
    tab->info.url = url;
    tab->info.loading = !url.isEmpty();
    return tab;
}

// Creates the tab's page and view at the extent of `window`. If `opening` is not null, the page is the new top-level
// browsing context that `opening` asks for (prHtmlPageOpen). Otherwise it is a new page that the user opened.
void openPage(Browser& b, Tab& tab, const PrAppFrame& window, bool shown, const PrHtmlWindowOpening* PR_NULLABLE opening) {
    tab.history = prHtmlSessionHistoryCreate();
    PrHtmlHost host = pageHost(tab);
    PrHtmlHost scripted = prHtmlJsEngineHost(b.engine, &host, true);
    tab.page = opening != nullptr ? prHtmlPageOpen(&scripted, opening) : prHtmlPageCreate(&scripted);
    prHtmlPageSetViewport(tab.page, window.extent);
    prHtmlPageSetDisplay(tab.page, &window.display);
    prHtmlPageSetUserPreferences(tab.page, &window.preferences);
    prHtmlPageSetLanguages(tab.page, b.languages);
    prHtmlPageSetVisibility(tab.page, visibilityOf(shown));
    PrHtmlViewDesc view{.page = tab.page, .compositor = b.compositor, .embed = tabId(tab)};
    PrHtmlView* made = prHtmlViewCreate(&view);
    prHtmlViewSetWindow(made, b.window);
    tab.view.store(made);
    b.open.push(&tab);
}

// Creates a tab for a new top-level browsing context that the opener's page asks for through window.open() or a
// hyperlink with a target, and returns its page, which the caller navigates. The browser blocks popups: it refuses an
// opening without transient user activation (html/#transient-activation). Runs on the page's thread. The new page
// starts at the opener's layout extent, and at the display and preferences of the page thread's latest Open task. The
// window's thread adds the tab to the strip after the opener and shows it (tabsRefresh).
PrHtmlPage* PR_NULLABLE openWindow(void* context, PrHtmlPage*, const PrHtmlWindowOpening* opening) {
    Tab& opener = *static_cast<Tab*>(context);
    Browser& b = *opener.browser;
    if (!prHtmlWindowOpeningIsActivated(opening))
        return nullptr;
    Tab* tab = newTab(b, prHtmlWindowOpeningUrl(opening));
    tab->pending = tab->info.url;
    tab->loadStarted = prClockNow(b.clock);
    PrAppFrame window = b.pageFrame;
    window.extent = prHtmlPageLayoutExtent(opener.page);
    openPage(b, *tab, window, false, opening);
    prMutexLock(&opener.mutex);
    opener.opened.push(tab);
    prMutexUnlock(&opener.mutex);
    browserWantFrame(b, frameCauseBit(FrameCause_Tab));
    return tab->page;
}

// Asks the window's thread to close the tab, whose page a script closed.
void closeWindow(void* context, PrHtmlPage*) {
    Tab& tab = *static_cast<Tab*>(context);
    prMutexLock(&tab.mutex);
    tab.closing = true;
    prMutexUnlock(&tab.mutex);
    browserWantFrame(*tab.browser, frameCauseBit(FrameCause_Tab));
}

// Cancels the tab's print if it is not ready yet.
void cancelPrint(Tab& tab) {
    prHtmlPrintJobDestroy(tab.printJob);
    tab.printJob = nullptr;
}

// Frees a tab's print, view, page and session history. The engine's realm for each page goes with the page.
void closePage(Tab& tab) {
    cancelPrint(tab);
    prHtmlViewDestroy(tab.view.exchange(nullptr));
    prHtmlPageDestroy(tab.page);
    prHtmlSessionHistoryDestroy(tab.history);
    tab.page = nullptr;
    tab.history = nullptr;
}

// Frees a tab whose page is closed.
void freeTab(Tab* tab) {
    prMutexReset(&tab->mutex);
    delete tab;
}

// Restyles the links of every open page, after the URLs that the history holds changed.
void linksChanged(Browser& b) {
    for (Tab* tab : b.open)
        prHtmlPageInvalidateHostStates(tab->page, PrDomHostState_Visited);
}

// What the window's thread asks of the page's thread.
enum {
    TaskKind_Open,
    TaskKind_Navigate,
    TaskKind_Show,
    TaskKind_Close,
    TaskKind_Visit,
    TaskKind_Forget,
    TaskKind_Print,
    TaskKind_GoToPage,
    TaskKind_GoTo,
    TaskKind_Languages,
    TaskKind_TimeZone,
    TaskKind_Shutdown,
};
typedef uint8_t TaskKind;

// A task for the page's thread, which frees it once it has run.
struct TabTask {
    Browser* browser;
    Tab* PR_NULLABLE tab;
    TaskKind kind;
    String url;                           // Open, Navigate: the URL to load, or empty for none. Visit: the URL that the
                                          // history recorded. Forget: the URL that it removed, or empty if it removed
                                          // all. Languages: the user's preferred languages
    PrAppFrame window{};                  // Open: the window as the page first sees it
    bool shown = false;                   // Open, Show: true if the tab is the active one
    PrTimeZone zone = kPrTimeZoneMissing; // TimeZone: the local zone

    // Print: the file to write the document to, and whether the document is written for archiving.
    PrAppDataSource file = kPrAppDataSourceNone;
    bool archival = false;

    // GoToPage, GoTo: the PDF that the window's thread saw the tab's viewer show, which the move is for, and the index
    // of the page or the destination to move to.
    PdfRef pdf;
    uint32_t page = 0;
    PrPdfDestination destination{};
};

// Returns a copy of `string`, and releases it.
String taken(PrRawString string) {
    String copy = prRawStringView(&string);
    prRawStringReset(&string);
    return copy;
}

// Publishes how the tab's print ended, with the document's bytes, for the window's thread to save to `file`.
void publishPrint(Browser& b, Tab& tab, PrAppDataSource file, PrStatus status, Array<uint8_t> bytes) {
    prMutexLock(&tab.mutex);
    tab.printBytes = move(bytes);
    tab.printFile = file;
    tab.printStatus = status;
    tab.printed = true;
    prMutexUnlock(&tab.mutex);
    browserWantFrame(b, frameCauseBit(FrameCause_Tab));
}

// Appends what a writer writes to the bytes that `context` points to (PrDrawWriterWriteFn).
void appendBytes(void* PR_NULLABLE context, uint32_t, PrByteView data) {
    static_cast<Array<uint8_t>*>(context)->append(data);
}

// Writes the tab's print as a PDF once it is ready, and publishes it (PrHtmlPrintJobReadyFn). The print is done with,
// so the images that only it drew may leave the cache.
void printReady(void* PR_NULLABLE context, PrHtmlPrintJob* job, PrStatus status) {
    Tab& tab = *static_cast<Tab*>(context);
    Browser& b = *tab.browser;
    Array<uint8_t> bytes;
    if (status == PrStatus_Ok) {
        PrDrawWriterOptions options = prDrawWriterOptionsDefault();
        options.compress = b.compress;
        options.images = b.images;
        // The writer rasterizes what PDF cannot express with the renderer that presents the print, which renders in
        // memory, and reads the print's textures in place on its device.
        options.rasterizer = b.printRenderer;
        options.tasks = b.workers;
        options.archival = tab.printArchival;
        PrDrawWriter* writer = nullptr;
        status = prDrawWriterCreateBackend(PrDrawWriterBackend_Pdf, &options, &writer);
        if (status == PrStatus_Ok && !prHtmlPrintJobWrite(job, writer, appendBytes, &bytes))
            status = PrStatus_InvalidState;
        prDrawWriterDestroy(writer);
    }
    PR_ASSERT(tab.printJob == job);
    cancelPrint(tab);
    prTextureCacheTrim(b.printTextures);
    publishPrint(b, tab, tab.printing, status, move(bytes));
}

// Starts the print for tabPrint, on the page's thread: a fresh load of the URL of the tab's document, which a new print
// replaces if it is not ready yet. The print publishes the document once it is ready (printReady).
void startPrint(Browser& b, Tab& tab, PrAppDataSource file, bool archival) {
    cancelPrint(tab);
    tab.printing = file;
    tab.printArchival = archival;
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(tab.page));
    String url = taken(prDomDocumentUrl(document));
    PrHtmlHost host = printHost(tab);
    PrHtmlHost scripted = prHtmlJsEngineHost(b.engine, &host, true);
    PrHtmlPrintJobDesc desc{
        .host = &scripted,
        .url = url,
        .paper = prLayoutPageBoxDefault(),
        .preferences = &b.pageFrame.preferences,
        .languages = b.languages,
        .ready = printReady,
        .readyContext = &tab,
    };
    PrStatus status = prHtmlPrintJobCreate(&desc, &tab.printJob);
    if (status != PrStatus_Ok)
        publishPrint(b, tab, file, status, Array<uint8_t>());
}

void runTask(void* PR_NULLABLE context) {
    TabTask* task = static_cast<TabTask*>(context);
    Browser& b = *task->browser;
    switch (task->kind) {
        case TaskKind_Open:
            b.pageFrame = task->window;
            openPage(b, *task->tab, task->window, task->shown, nullptr);
            if (!task->url.isEmpty())
                navigate(*task->tab, task->url);
            break;
        case TaskKind_Navigate:
            navigate(*task->tab, task->url);
            break;
        case TaskKind_Show:
            prHtmlPageSetVisibility(task->tab->page, visibilityOf(task->shown));
            break;
        case TaskKind_Close:
            b.open.removeFirst(task->tab);
            closePage(*task->tab);
            freeTab(task->tab);
            break;
        case TaskKind_Visit:
            if (b.visitedUrls.add(task->url))
                linksChanged(b);
            break;
        case TaskKind_Print:
            startPrint(b, *task->tab, task->file, task->archival);
            break;
        case TaskKind_GoToPage:
        case TaskKind_GoTo: {
            // A move is for the PDF that the chrome showed, and is dropped if the tab's document has moved on since.
            PrHtmlPdfViewer* viewer = prHtmlWindowPdfViewer(prHtmlPageWindow(task->tab->page));
            if (viewer == nullptr || prHtmlPdfViewerPdf(viewer) != task->pdf.get())
                break;
            if (task->kind == TaskKind_GoToPage)
                prHtmlPdfViewerGoToPage(viewer, task->page);
            else
                prHtmlPdfViewerGoTo(viewer, &task->destination);
            break;
        }
        case TaskKind_Forget:
            if (task->url.isEmpty())
                b.visitedUrls.clear();
            else
                b.visitedUrls.erase(task->url);
            linksChanged(b);
            break;
        case TaskKind_Languages:
            b.languages = task->url;
            prHtmlJsEngineSetLanguages(b.engine, b.languages);
            for (Tab* tab : b.open)
                prHtmlPageSetLanguages(tab->page, b.languages);
            break;
        case TaskKind_TimeZone:
            prHtmlJsEngineSetTimeZone(b.engine, task->zone);
            break;
        case TaskKind_Shutdown:
            // The engine goes before the pages, since its objects' finalizers reach the pages' windows. The prints that
            // are not ready go first, with their pages.
            for (Tab* tab : b.open) {
                cancelPrint(*tab);
                prHtmlViewDestroy(tab->view.exchange(nullptr));
            }
            prHtmlJsEngineDestroy(b.engine);
            b.engine = nullptr;
            for (Tab* tab : b.open) {
                closePage(*tab);
                freeTab(tab);
            }
            b.open.clear();
            prDomAgentStop(b.agent);
            break;
    }
    delete task;
}

void post(Browser& b, TabTask* task) {
    prDomAgentPost(b.agent, runTask, task);
}

// Returns what the chrome shows of a tab's page now. While the navigation that the window asked for waits for its
// response, the page's URL is the navigation's.
TabInfo infoOf(Tab& tab) {
    TabInfo info;
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(tab.page));
    info.url = taken(prDomDocumentUrl(document));
    info.title = taken(prDomDocumentTitle(document));
    bool navigating = prHtmlPageIsNavigating(tab.page);
    if (!navigating)
        tab.pending.clear();
    if (!tab.pending.isEmpty())
        info.url = tab.pending;
    info.loading = navigating || prHtmlPageIsFetching(tab.page);
    uint32_t length = prHtmlSessionHistoryLength(tab.history);
    uint32_t index = prHtmlSessionHistoryIndex(tab.history);
    info.canGoBack = length != 0 && index > 0;
    info.canGoForward = index + 1 < length;
    if (const PrHtmlView* view = tab.view.load())
        info.output = prHtmlViewOutput(view);
    if (const PrHtmlPdfViewer* viewer = prHtmlWindowPdfViewer(prHtmlPageWindow(tab.page))) {
        info.pdf = PdfRef(prHtmlPdfViewerPdf(viewer));
        info.pdfPage = prHtmlPdfViewerCurrentPage(viewer);
    }
    return info;
}

// Prints how long a navigation took to settle, once its document is complete and the last frame shows all of it. Until
// then, the load's tasks take turns with input and rendering updates on the page's thread.
void reportLoad(Tab& tab, const TabInfo& info) {
    if (prClockTimeIsNone(tab.loadStarted) || info.loading)
        return;
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(tab.page));
    const PrCssPresentation* presentation = prHtmlPagePresentation(tab.page);
    if (prHtmlDocumentReadyState(document) != PrHtmlDocumentReadyState_Complete || presentation == nullptr ||
            prHtmlPageRendersNext(tab.page))
        return;
    double seconds = prClockElapsed(tab.browser->clock, tab.loadStarted) / 1000;
    printError("browser: {} settled in {:.2f} s\n", info.url, seconds);
    tab.loadStarted = prClockTimeNone();
}

// Publishes what changed of each open tab since the last run, and asks the window for a frame to show it.
void publish(Browser& b) {
    bool changed = false;
    for (Tab* tab : b.open) {
        // A document names its icon in its head, so the icon is looked for once the document has loaded. The chrome
        // shows the last document's icon until then. Only this thread writes what is published, so it reads it without
        // the mutex.
        TabInfo info = infoOf(*tab);
        reportLoad(*tab, info);
        info.iconUrl = tab->published.iconUrl;
        if (!info.loading && !tabInfoShowsSameDocument(info, tab->published))
            info.iconUrl = taken(prHtmlPageIconUrl(tab->page));
        if (tabInfoIsSame(info, tab->published))
            continue;
        prMutexLock(&tab->mutex);
        tab->published = info;
        tab->changed = true;
        prMutexUnlock(&tab->mutex);
        changed = true;
    }
    if (changed)
        browserWantFrame(b, frameCauseBit(FrameCause_Tab));
}

// ---------------------------------------------------------------------------------------------------------------------
// The window's thread

// Writes the history to its file, if the platform names a data directory to keep it in.
void saveHistory(const Browser& b) {
    if (!b.historyPath.isEmpty() && !historySave(b.files, b.historyPath, b.history))
        printError("browser: cannot save the history to {}\n", b.historyPath);
}

// Records the tab's document in the history once it has loaded. A URL that the tab did not show last is a visit, which
// the page's thread learns of, so that links to it are visited. The title that the document names later goes to the
// visit.
void record(Browser& b, Tab& tab) {
    const TabInfo& info = tab.info;
    if (info.loading || addressIsBlank(info.url) || addressIsBrowserPage(info.url))
        return;
    if (info.url != tab.recorded) {
        tab.recorded = info.url;
        historyRecord(&b.history, info.url, info.title, prClockSystemNow(b.clock));
        post(b, new TabTask{.browser = &b, .tab = nullptr, .kind = TaskKind_Visit, .url = info.url});
    } else if (!historySetTitle(&b.history, info.url, info.title)) {
        return;
    }
    saveHistory(b);
}

// A document that the window's thread saves, which lives until its write ends.
struct Saving {
    Array<uint8_t> bytes;
};

// Adds the tabs that the page's thread opened for the tab to the strip, after the tab, and activates each in turn, so
// the last one shows.
void adoptOpened(Browser& b, Tab& tab) {
    prMutexLock(&tab.mutex);
    Array<Tab*> opened = move(tab.opened);
    prMutexUnlock(&tab.mutex);
    for (Tab* added : opened) {
        b.tabs.push(added);
        prKitTabsInsert(b.tabStrip, tabId(*added), prKitTabsIndex(b.tabStrip, tabId(tab)) + 1);
        tabActivate(b, *added);
    }
}

// Saves what a tab's print made to the file that its Save dialog answered, or says why it cannot.
void savePrint(Browser& b, Array<uint8_t> bytes, PrAppDataSource file, PrStatus status) {
    if (status == PrStatus_Io) {
        printError("browser: the page did not load to print\n");
        return;
    }
    if (status != PrStatus_Ok) {
        printError("browser: the page cannot be printed: {}\n", prStatusName(status));
        return;
    }
    Saving* saving = new Saving{move(bytes)};
    prAppDataWriteFile(b.app, file, 0, 0, PrByteView{saving->bytes.data(), saving->bytes.count()},
        [](void* PR_NULLABLE context, PrStatus status) {
            if (status != PrStatus_Ok)
                printError("browser: cannot save the printed page: {}\n", prStatusName(status));
            delete static_cast<Saving*>(context);
        }, saving);
}

} // namespace

Tab* tabOpen(Browser& b, PrStringView url, uint32_t index) {
    Tab* tab = newTab(b, url);
    b.tabs.push(tab);
    prKitTabsInsert(b.tabStrip, tabId(*tab), index);
    post(b,
        new TabTask{.browser = &b, .tab = tab, .kind = TaskKind_Open, .url = tab->info.url, .window = b.pageWindow});
    return tab;
}

uint64_t tabId(const Tab& tab) {
    return tab.id;
}

Tab* PR_NULLABLE tabFromId(const Browser& b, uint64_t id) {
    for (Tab* tab : b.tabs) {
        if (id != 0 && tab->id == id)
            return tab;
    }
    return nullptr;
}

Tab* PR_NULLABLE tabAt(const Browser& b, uint32_t index) {
    return tabFromId(b, prKitTabsAt(b.tabStrip, index));
}

void tabOpenNext(Browser& b, PrStringView url) {
    uint32_t at = prKitTabsIndex(b.tabStrip, prKitTabsSelected(b.tabStrip)) + 1;
    tabActivate(b, *tabOpen(b, url, at));
}

void tabsLoad(Browser& b, PrStringView url, TabTarget target) {
    Tab* tab = browserActiveTab(b);
    if (target == TabTarget_New || tab == nullptr)
        tabOpenNext(b, url);
    else
        tabNavigate(b, *tab, url);
}

void tabsShowHistory(Browser& b) {
    for (Tab* tab : b.tabs) {
        if (tab->info.url == kAddressHistory) {
            tabActivate(b, *tab);
            return;
        }
    }
    const Tab* tab = browserActiveTab(b);
    bool start = tab != nullptr && addressIsBlank(tab->info.url) && !tab->info.loading;
    tabsLoad(b, kAddressHistory, start ? TabTarget_Active : TabTarget_New);
}

void tabClose(Browser& b, Tab& tab) {
    adoptOpened(b, tab);
    if (!addressIsBlank(tab.info.url)) {
        b.closed.push(tab.info.url);
        if (b.closed.count() > kMaxClosed)
            b.closed.erase(0);
    }
    b.tabs.erase(b.tabs.find(&tab));
    prKitTabsRemove(b.tabStrip, tabId(tab));
    post(b, new TabTask{.browser = &b, .tab = &tab, .kind = TaskKind_Close});
    // The window keeps a tab: closing the last one opens the start page.
    if (b.tabs.isEmpty())
        tabOpen(b, PrStringView{}, 0);
    tabsShowActive(b);
}

void tabActivate(Browser& b, Tab& tab) {
    prKitTabsSelect(b.tabStrip, tabId(tab));
    tabsShowActive(b);
}

void tabsShowActive(Browser& b) {
    Tab* active = browserActiveTab(b);
    if (active == nullptr || active->shown.load())
        return;
    for (Tab* tab : b.tabs) {
        bool shown = tab == active;
        if (tab->shown.exchange(shown) != shown)
            post(b, new TabTask{.browser = &b, .tab = tab, .kind = TaskKind_Show, .shown = shown});
    }
    b.chrome.addressTab = nullptr;
    browserWantFrame(b, frameCauseBit(FrameCause_Chrome));
}

void tabNavigate(Browser& b, Tab& tab, PrStringView url) {
    tab.info.url = url;
    tab.info.loading = true;
    post(b, new TabTask{.browser = &b, .tab = &tab, .kind = TaskKind_Navigate, .url = tab.info.url});
}

void tabTraverse(Tab& tab, int32_t delta) {
    if (PrHtmlView* view = tab.view.load())
        prHtmlViewPostTraverse(view, delta);
}

void tabGoToPage(Browser& b, Tab& tab, uint32_t index) {
    if (!tab.info.pdf || index >= prPdfDocumentPageCount(tab.info.pdf.document()))
        return;
    tab.info.pdfPage = index;
    post(b, new TabTask{.browser = &b, .tab = &tab, .kind = TaskKind_GoToPage, .pdf = tab.info.pdf, .page = index});
}

void tabGoTo(Browser& b, Tab& tab, const PrPdfDestination& destination) {
    if (!tab.info.pdf || destination.page >= prPdfDocumentPageCount(tab.info.pdf.document()))
        return;
    tab.info.pdfPage = destination.page;
    post(b, new TabTask{
        .browser = &b,
        .tab = &tab,
        .kind = TaskKind_GoTo,
        .pdf = tab.info.pdf,
        .destination = destination,
    });
}

void tabPrint(Browser& b, Tab& tab, PrAppDataSource file, bool archival) {
    post(b, new TabTask{.browser = &b, .tab = &tab, .kind = TaskKind_Print, .file = file, .archival = archival});
}

bool tabsRefresh(Browser& b) {
    bool changed = false;
    Array<Tab*> opening;
    Array<Tab*> closing;
    for (Tab* tab : b.tabs) {
        prMutexLock(&tab->mutex);
        bool taken = tab->changed;
        if (taken)
            tab->info = tab->published;
        tab->changed = false;
        if (!tab->opened.isEmpty())
            opening.push(tab);
        if (tab->closing)
            closing.push(tab);
        tab->closing = false;
        bool printed = tab->printed;
        Array<uint8_t> printBytes = move(tab->printBytes);
        PrAppDataSource printFile = tab->printFile;
        PrStatus printStatus = tab->printStatus;
        tab->printed = false;
        prMutexUnlock(&tab->mutex);
        if (printed)
            savePrint(b, move(printBytes), printFile, printStatus);
        if (taken)
            record(b, *tab);
        changed = changed || taken;
    }
    for (Tab* tab : opening)
        adoptOpened(b, *tab);
    for (Tab* tab : closing)
        tabClose(b, *tab);
    return changed || !opening.isEmpty() || !closing.isEmpty();
}

void tabsForget(Browser& b, PrStringView url) {
    if (url.isEmpty())
        b.history.clear();
    else if (!historyRemove(&b.history, url))
        return;
    saveHistory(b);
    post(b, new TabTask{.browser = &b, .tab = nullptr, .kind = TaskKind_Forget, .url = url});
}

void tabsSetLanguages(Browser& b, PrApp* app) {
    PrTextBuffer platform = {};
    prAppLanguages(app, &platform);
    PrTextBuffer languages = {};
    prLocaleIdListCanonicalize(prTextBufferView(&platform), &languages);
    String list(prTextBufferView(&languages));
    post(b, new TabTask{.browser = &b, .tab = nullptr, .kind = TaskKind_Languages, .url = list});
    prTextBufferReset(&languages);
    prTextBufferReset(&platform);
}

void tabsSetTimeZone(Browser& b, PrApp* app) {
    // A zone that the platform names that is none of the database's, as one newer than its release, is UTC.
    PrTextBuffer name = {};
    prAppTimeZone(app, &name);
    PrTimeZone zone = prTimeZoneFromName(prTextBufferView(&name), nullptr);
    prTextBufferReset(&name);
    b.localZone = zone != kPrTimeZoneMissing ? zone : PrTimeZone(PrTimeZone_UTC);
    post(b, new TabTask{.browser = &b, .tab = nullptr, .kind = TaskKind_TimeZone, .zone = b.localZone});
}

void tabsRun(Browser& b) {
    while (prDomAgentWait(b.agent, -1)) {
        prDomAgentRun(b.agent, kTaskBudget);
        publish(b);
        // Ends the frame of the cache that the pages decode the images that they read back into.
        if (b.rasterizerTextures != nullptr)
            prTextureCacheTrim(b.rasterizerTextures);
    }
}

void tabsShutdown(Browser& b) {
    if (b.started) {
        post(b, new TabTask{.browser = &b, .kind = TaskKind_Shutdown});
        prThreadJoin(&b.thread);
        b.started = false;
    } else {
        prHtmlJsEngineDestroy(b.engine);
        b.engine = nullptr;
        for (Tab* tab : b.tabs)
            freeTab(tab);
    }
    b.tabs.clear();
}

} // namespace browser
