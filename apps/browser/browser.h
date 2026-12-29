// The browser: its tabs, the chrome around them, and what every tab's page shares.
//
// The browser runs on two threads:
//
//   - The window's thread takes the window's events and frames. It builds the chrome with Studio Kit, posts input and
//     frames to the active tab's view, and presents the window's compositor: the chrome's scene, which shows the active
//     tab's page in its page's box.
//   - The page's thread runs the agent's event loop (prDomAgentRun), which runs every tab's page and their rendering
//     updates. It opens and closes the tabs' pages, and after each run it publishes what the chrome shows of each tab.
//     Each rendering update of a tab ends with its view committing the tab's frame to the window's compositor, for the
//     tab's embed, which asks the window for a frame.

#pragma once

#include "pr/app.h"
#include "pr/app_host.h"
#include "pr/app_keymap.h"
#include "pr/array.h"
#include "pr/atomic.h"
#include "pr/audio_mixer.h"
#include "pr/base.h"
#include "pr/cache.h"
#include "pr/clock.h"
#include "pr/command.h"
#include "pr/compress.h"
#include "pr/draw_display.h"
#include "pr/draw_glyph.h"
#include "pr/draw_renderer.h"
#include "pr/fetch.h"
#include "pr/file.h"
#include "pr/font_set.h"
#include "pr/gpu.h"
#include "pr/html_js.h"
#include "pr/html_page.h"
#include "pr/html_print.h"
#include "pr/html_storage.h"
#include "pr/html_view.h"
#include "pr/http.h"
#include "pr/image.h"
#include "pr/kit.h"
#include "pr/kit_choice.h"
#include "pr/layout_compositor.h"
#include "pr/layout_scene.h"
#include "pr/media.h"
#include "pr/mutex.h"
#include "pr/net.h"
#include "pr/set.h"
#include "pr/storage.h"
#include "pr/string.h"
#include "pr/task.h"
#include "pr/text.h"
#include "pr/texture.h"
#include "pr/thread.h"
#include "pr/time.h"
#include "pr/time_zone.h"
#include "pr/time_zones.h"
#include "pr/tls.h"
#include "pr/ui.h"

#include "apps/browser/favorites.h"
#include "apps/browser/frame_state.h"
#include "apps/browser/history.h"
#include "apps/browser/pdf_navigation.h"
#include "apps/browser/statistics.h"
#include "apps/browser/tab_info.h"

#include <stdint.h>

PR_ASSUME_NONNULL_BEGIN

namespace browser {

using namespace pr;

// ---------------------------------------------------------------------------------------------------------------------
// Tabs

struct Browser;

// A command of the browser's table (commands.cpp).
struct CommandSpec;

// A request for the window's semantic tree or an action on it, which the page's thread answers (semantics.h).
struct SemanticsRequest;

// The context that the registry passes to one of the browser's commands: the browser and the command.
struct CommandContext {
    Browser* browser;
    const CommandSpec* spec;
};

// A page with a session history of its own, which the window's compositor shows for the tab's id as its embed. The
// window's thread creates a tab and posts the opening of its page to the page's thread. From then on, the page's thread
// owns the page, and it frees the tab once the page closes.
struct Tab {
    Browser* browser = nullptr;
    uint64_t id = 0;                // the tab's id (tabId)

    // The view of the tab's page, which is null until the page's thread opens the page. The window's thread posts input
    // and frames to it.
    Atomic<PrHtmlView*> view;

    // True while the tab is the active one, whose page the window shows.
    Atomic<bool> shown;

    // The window's thread's state: the factor that the page is zoomed by, and what the chrome shows of the page.
    float zoom = 1;
    TabInfo info;

    // The URL of the tab's last visit that the history recorded, so that a document that publishes again is not visited
    // again.
    String recorded;

    // What the page's thread last published, under the mutex. `changed` is true from a publication until the window's
    // thread takes it.
    PrMutex mutex{};
    TabInfo published;
    bool changed = false;

    // `opened` holds the tabs that the page's thread created for the page's window.open() calls and hyperlinks. The
    // window's thread adds them to the strip after this tab. `closing` is true if a script closed the tab's page, and
    // the window's thread then closes the tab.
    Array<Tab*> opened;
    bool closing = false;

    // A print that the page's thread made for the window's thread to save, under the mutex: the document's bytes, the
    // file that a Save dialog answered for it, and how its print ended: Ok, Io if the document did not load, or another
    // status if it could not be written. `printed` is true from the print until the window's thread takes it.
    Array<uint8_t> printBytes;
    PrAppDataSource printFile = kPrAppDataSourceNone;
    PrStatus printStatus = PrStatus_Ok;
    bool printed = false;

    // The page's thread's state. `pending` is the URL of the navigation that the window asked for, which the chrome
    // shows until the page's document is the new one. `loadStarted` is when that navigation started, on the browser's
    // clock, and absent once its load has been reported.
    PrHtmlSessionHistory* PR_NULLABLE history = nullptr;
    PrHtmlPage* PR_NULLABLE page = nullptr;
    String pending;
    PrClockTime loadStarted{};

    // The page's thread's print of the tab's document, which loads it afresh until it is ready to write, the file that
    // the document goes to, and whether it is written for archiving. A print that is not ready yet gives way to the
    // tab's next print, and to its closing.
    PrHtmlPrintJob* PR_NULLABLE printJob = nullptr;
    PrAppDataSource printing = kPrAppDataSourceNone;
    bool printArchival = false;
};

// ---------------------------------------------------------------------------------------------------------------------
// The browser

// A store's failure that the user was last told of, and whether to tell them of it in the next round: each new failure
// opens a dialog once.
struct StorageNotice {
    PrStatus status = PrStatus_Ok;
    bool open = false;
};

// The views of the sidebar beside a PDF.
enum {
    PdfSidebarView_Thumbnails,      // a thumbnail of each page
    PdfSidebarView_Outline,         // the PDF's outline (pr/pdf_outline.h)
};
typedef uint8_t PdfSidebarView;

// A thumbnail of a page of a PDF that a worker draws for the chrome (prHtmlPdfThumbnailDraw), and asks the window for a
// frame to show. `done` is set last, once the job no longer touches what it holds, and the chrome then frees it.
struct ThumbnailJob {
    Browser* browser;
    PdfRef pdf;
    uint32_t page = 0;
    Atomic<bool> done;
};

// The chrome's state between rounds, on the window's thread.
struct Chrome {
    // The address bar. While the bar has focus, its text is the user's. Otherwise it shows the URL of the active tab.
    // `typed` is the text that the user last typed, which the suggestions under the bar match. `addressFocused` is true
    // if the bar had focus at the end of the last round.
    String address;
    const Tab* PR_NULLABLE addressTab = nullptr; // the tab whose URL the bar shows
    String typed;
    bool addressFocused = false;

    bool focusAddress = false;      // true to move focus to the address bar in the next round
    bool releaseFocus = false;      // true to take focus from the chrome in the next round, as a press in the page does
    bool favoritesBar = true;       // true while the favorites bar shows
    bool statistics = false;        // true while the frames' statistics show over the page

    // The history page: the text that its search matches, and what its dialog deletes of the browsing data.
    // `openDelete` is true to open the dialog in the next round.
    String historyQuery;
    bool openDelete = false;
    bool deleteHistory = true;      // the history, which also makes every link unvisited
    bool deleteCache = true;        // the HTTP cache's responses
    bool deleteSiteData = false;    // every origin's local storage

    StorageNotice siteData;         // the sites' local storage (prHtmlStorageProviderStatus)
    StorageNotice cache;            // the HTTP cache (browserCacheStatus)

    // The page field of a tab that shows a PDF, which shows the current page's number. While the field has focus, its
    // text is the user's. `pageTab` is the tab whose page the field shows, and `focusPage` is true to move focus to the
    // field in the next round.
    String pageText;
    const Tab* PR_NULLABLE pageTab = nullptr;
    bool pageFocused = false;
    bool focusPage = false;

    // The sidebar beside a PDF that the active tab shows: whether it shows, and the view that the user chose, which is
    // the thumbnails' for a PDF without an outline. `outlinePdf` keeps the PDF whose outline `outline` shows, and
    // `outlineFold` is the fold that a round asked for, which the next round applies before its rows read the outline.
    // A view brings the current page's row into view when the PDF, the page or the view changes.
    bool pdfSidebar = false;
    PdfSidebarView pdfView = PdfSidebarView_Thumbnails;
    PdfRef outlinePdf;
    OutlineRows outline;
    PrKitTreeFold outlineFold{.row = kPrKitRowNone};

    // The item that the user went to last, which is the current section while its page is current.
    uint32_t outlineChosen = kPrPdfOutlineItemNone;

    // The cursors of the sidebar's views, and the PDF, page and view that a view last brought into view.
    PrKitSelection outlineSelection{};
    PrKitSelection thumbnailSelection{};
    PdfRef followedPdf;
    uint32_t followedPage = 0;
    PdfSidebarView followedView = PdfSidebarView_Thumbnails;

    // The thumbnails that workers draw, which the chrome frees once they are done (ThumbnailJob).
    Array<ThumbnailJob*> thumbnailJobs;

    // The box that the active tab's page fills, or none while the tab shows the start page. Its bounds come from the
    // layout of the last frame, in px, and are empty while there is no box.
    PrLayoutNode slot = kPrLayoutNodeNone;
    PrRect page{};
};

// A cause that a thread other than the window's asks for a frame with, beside the FrameCause bits: the active tab's
// compositor wants a frame. The next frame finds out from the compositor's counts whether a commit or a scroll asked.
constexpr FrameCauses kFrameCompositorAsked = FrameCauses(1) << FrameCause_Count;

// The browser's state, which main() composes.
struct Browser {
    PrClock* PR_NULLABLE clock = nullptr;      // the application's clock, which the pages and the frames run on
    PrFileSystem* PR_NULLABLE files = nullptr;

    // The options of the command line.
    Array<String> arguments;                // the addresses that it names, as the address bar reads them
    Array<String> addresses;                // the URLs that open first, a tab each, which the arguments resolve to
    String cacheDirectory;                  // the HTTP cache's directory, or empty for the platform's cache directory
    bool stats = false;                     // true to print the frames' statistics once a second

    // What every page shares: text, images, media, storage, the network, the agent whose event loop runs the pages, and
    // the script engine of the agent.
    PrFontSet* PR_NULLABLE fonts = nullptr;
    PrFontSystem* PR_NULLABLE system = nullptr;
    PrTextShaper* PR_NULLABLE shaper = nullptr;
    PrTextFont* PR_NULLABLE font = nullptr;
    PrCompressCodecSet* PR_NULLABLE compress = nullptr;
    PrImageCodecSet* PR_NULLABLE images = nullptr;
    PrMediaCodec* PR_NULLABLE media = nullptr;
    PrAudioOutput* PR_NULLABLE audioOutput = nullptr;
    PrAudioMixer* PR_NULLABLE mixer = nullptr;
    PrTaskPool* PR_NULLABLE io = nullptr;      // writes the files of the cache and of local storage
    PrTaskPool* PR_NULLABLE workers = nullptr; // threads that share the agent's work with the page's thread, such as
                                               // restyles
    PrStorage* PR_NULLABLE cache = nullptr;
    PrStatus cacheOpened = PrStatus_Ok;     // why the cache's directory did not open, if it did not: the cache is then
                                            // kept in memory
    PrHtmlStorageProvider* PR_NULLABLE localStorage = nullptr;
    PrHtmlStorageProvider* PR_NULLABLE sessionStorage = nullptr;
    PrNet* PR_NULLABLE net = nullptr;
    PrTls* PR_NULLABLE tls = nullptr;
    PrHttp* PR_NULLABLE http = nullptr;
    PrFetchNetwork* PR_NULLABLE network = nullptr;  // fetches from the network, with the HTTP cache
    PrFetchNetwork* PR_NULLABLE fetcher = nullptr;  // answers the browser's own pages, and passes the rest to `network`
    PrDomAgent* PR_NULLABLE agent = nullptr;
    PrHtmlJsEngine* PR_NULLABLE engine = nullptr;

    // What the tabs' prints present their documents with (pr/html_print.h): lib/draw's CPU renderer on a memory device
    // of their own, whose cache realizes their images on `workers` and wakes the agent as each arrives. The writer
    // reads the images in place there, as it cannot on the window's device. A print presents with them even where the
    // window renders in memory too, so that what a print writes never depends on what the window renders with.
    PrGpuDevice* PR_NULLABLE printDevice = nullptr;
    PrTextureCache* PR_NULLABLE printTextures = nullptr;
    PrDrawGlyphDecoderSet* PR_NULLABLE printGlyphs = nullptr;
    PrDrawRenderer* PR_NULLABLE printRenderer = nullptr;

    // The local time zone as it was at the start or at the latest TimeZoneChanged event, which the window's thread
    // reads (tabsSetTimeZone).
    PrTimeZone localZone = PrTimeZone_UTC;

    // The page's thread, and the tabs whose pages are open on it. Only the page's thread reads `open`.
    PrThread thread{};
    bool started = false;
    Array<Tab*> open;

    // The window frame of the page thread's latest Open task. Pages that window.open() opens start at its display and
    // preferences. Used on the page's thread.
    PrAppFrame pageFrame{};

    // The user's preferred languages, as the application reports them (prAppLanguages), canonical
    // (prLocaleIdListCanonicalize), which the pages and their scripts take. Only the page's thread reads them.
    String languages;

    // The URLs that the history holds, which make links to them visited (html/#selector-visited). The pages' restyles
    // read the set, on the page's thread and its workers. Tasks on the page's thread change it, which run between
    // restyles. main() fills it from the history before the thread starts.
    Set<String> visitedUrls;

    // The window's thread's tabs, in no order, and the tab strip's tabs, by their ids (tabId): their order, and the
    // active tab, which the strip selects. `closed` holds the URLs of closed tabs, the most recent last, which reopen
    // in turn.
    Array<Tab*> tabs;
    Atomic<uint64_t> tabIds;        // the number of tabs made on either thread, which numbers the next one
    PrKitTabs* PR_NULLABLE tabStrip = nullptr;
    Array<String> closed;

    // The user's favorites and history, and the files that keep them, which are empty if the platform names no data
    // directory.
    Array<Favorite> favorites;
    String favoritesPath;
    Array<Visit> history;
    String historyPath;

    // The chrome: Studio Kit over a layout tree of its own, shaped on the window's thread, in the color scheme of the
    // user's preferences, and the images of the tabs' icons, by URL.
    PrTextShaper* PR_NULLABLE chromeShaper = nullptr;
    PrLayoutTree* PR_NULLABLE tree = nullptr;
    PrUi* PR_NULLABLE ui = nullptr;
    PrKit* PR_NULLABLE kit = nullptr;
    PrCache* PR_NULLABLE icons = nullptr;

    Chrome chrome;

    // The browser's commands and the chords bound to them (commands.h), and the context of each command, by its index
    // in the registry.
    PrCommandRegistry* PR_NULLABLE commands = nullptr;
    PrAppKeymap* PR_NULLABLE keymap = nullptr;
    Array<CommandContext> commandContexts;

    // What presents the window: the chrome's scene, committed by its frames, and the pages of the tabs, each committed
    // by its view for the tab's id, which the chrome's page box shows for the active tab.
    PrLayoutCompositor* PR_NULLABLE compositor = nullptr;

    // The pointer's last position in the window, in px, and the buttons pressed in the page. While a button is pressed
    // in the page, the pointer's events go to the page.
    PrVec2 pointer{};
    uint32_t pageButtons = 0;

    // What the window's thread presents with. The main window renders the compositor's list through `presenter`, and
    // each portal window of the chrome renders through a presenter of its own, which the UI context creates
    // (prUiSetRenderer).
    PrApp* PR_NULLABLE app = nullptr;
    PrAppHost* PR_NULLABLE host = nullptr;          // serves the commands to automation

    // The requests of automation that the page's thread answers (semantics.h), until the window's thread takes their
    // answers. The page's thread marks each answered under the mutex.
    PrMutex semanticsMutex{};
    Array<SemanticsRequest*> semanticsRequests;
    PrAppWindow* PR_NULLABLE window = nullptr;
    PrTaskPool* PR_NULLABLE pool = nullptr;
    PrGpuDevice* PR_NULLABLE device = nullptr;
    PrDrawRenderer* PR_NULLABLE renderer = nullptr;
    PrDrawDisplay* PR_NULLABLE display = nullptr;
    PrDrawDisplayPresenter* PR_NULLABLE presenter = nullptr;

    // The cache on `device` that realizes the images of the pages and the chrome. It realizes images on `pool` and
    // requests a frame when an image arrives.
    PrTextureCache* PR_NULLABLE textures = nullptr;

    // Decodes bitmap and SVG glyphs, such as emoji, with their images in textures of `textures`.
    PrDrawGlyphDecoderSet* PR_NULLABLE glyphs = nullptr;

    // The renderers that the page's thread draws the pages' own content with, such as their canvases: one of the
    // renderer's kind on `device`, and one on a memory device with the cache there, which draws what the pages read
    // back (PrHtmlHost::rasterizer). The page's thread trims the cache.
    PrDrawRenderer* PR_NULLABLE content = nullptr;
    PrGpuDevice* PR_NULLABLE memory = nullptr;
    PrDrawRenderer* PR_NULLABLE rasterizer = nullptr;
    PrTextureCache* PR_NULLABLE rasterizerTextures = nullptr;

    PrUVec2 extent{};                               // the extent of the window's last frame, in target pixels
    PrAppDisplay shownOn = prAppDisplayDefault();

    // The causes that other threads asked for a frame with since the window's thread last took them (FrameCauses and
    // kFrameCompositorAsked). It starts zero, as the browser is static.
    Atomic<uint32_t> wanted;

    // The window's last frame as the pages see it: the extent of the page's box, at the active tab's zoom. A tab's page
    // opens at this extent.
    PrAppFrame pageWindow{};

    // The page's rectangle in the frame being made, in target pixels, whether the window's compositor presented the
    // frame, whether the frame's rendering reached the window, and whether it waits for the device's pipelines to
    // compile (PrStatus_Pending), so that the window shows the frame before and asks for another.
    PrIVec2 pageOrigin{};
    PrUVec2 pageExtent{};
    bool presented = false;
    bool frameRendered = false;
    bool framePending = false;

    // The frames' statistics. The window counts each frame under each cause that asked for it, and counts the frames
    // that it rendered and those that it skipped. The sums run for a second of frame time from `statsSince`, and then
    // become the figures that the statistics panel and --stats show. The GPU's time is added on the device's thread
    // while the window collects it (browserCollectsStats), and the threads' work is read from their profiling's scopes
    // from `statsCursor` on (prPerfRead). `framesHandled` and `framesRendered` count from the first frame.
    uint64_t framesHandled = 0;
    uint64_t framesRendered = 0;
    PrClockTime statsSince{};          // a time of PrAppFrame::time, or absent before the first frame
    uint32_t statsFrames = 0;          // every frame, whether it rendered or not
    uint32_t statsRendered = 0;
    uint32_t statsSkipped = 0;
    uint32_t statsEventCount = 0;
    double statsCpu = 0;                         // milliseconds of the rendered frames' own work on the window's thread
    double statsWait = 0;                        // milliseconds that the rendered frames waited for the display
    double statsSubmit = 0;                      // milliseconds that the rendered frames took to submit
    double statsLongestFrame = 0;
    double statsSkippedCpu = 0;                  // milliseconds of the skipped frames on the window's thread
    double statsEvents = 0;                      // milliseconds on the window's thread handling its input
    double statsLongestEvent = 0;
    uint64_t statsCursor = 0;
    Array<WorkFigure> statsWork;
    Atomic<uint64_t> statsGpu;                   // microseconds on the GPU, from zero as the browser is static

    // The GPU's time on the renderer's prepares, in microseconds, by PrDrawSurfaceCause and then the frames' data, and
    // the frames whose prepares were timed and the spans that were not, added on the device's thread.
    Atomic<uint64_t> statsPrepare[PrDrawSurfaceCause_Count + 1];
    Atomic<uint32_t> statsTimed;
    Atomic<uint32_t> statsUntimed;
    uint32_t statsCauses[FrameCause_Count] = {}; // by FrameCause
    uint32_t statsOwn = 0;                       // frames that only the statistics' refresh asked for
    FrameFigures statsShown{};

    // The work that the renderer prepared for the last frame, and the pixels of the target that it drew into.
    PrDrawStats statsLast{};
    uint64_t statsPixels = 0;

    // The frame being made: the causes that asked for it, and whether it skips rendering because it would show what the
    // window shows.
    FrameCauses frameCauses = 0;
    bool frameSkipped = false;

    // What asks for the next frame, on the window's thread: the causes recorded since the last frame, the times that
    // the last frame's outputs asked for a frame at, each absent for none, and which of its outputs asked for another
    // frame at once.
    FrameCauses asked = 0;
    PrClockTime chromeDue{};
    PrClockTime pageDue{};
    PrClockTime imageDue{};
    PrClockTime statsDue{};
    bool chromeWanted = false;
    bool pageWanted = false;
    bool compositorWanted = false;

    // The state that the last frame drew, against which the next frame finds its causes and whether it must render, and
    // the counts of changes of the window's compositor at that frame. `framed` is false before the first frame.
    // `framedShows` is true if the window shows the rendering of that state: the last frame that rendered reached the
    // window, and every frame since skipped.
    bool framed = false;
    bool framedShows = false;
    FrameState framedState;
    uint32_t framedChanges = 0;        // the compositor's commits and removals
    uint32_t framedScrolls = 0;
};

// Asks the window's thread for a frame, for `causes` (FrameCauses and kFrameCompositorAsked). Any thread may call it.
void browserWantFrame(Browser& b, FrameCauses causes);

// Returns true while the window collects the GPU's time for the frames' statistics.
bool browserCollectsStats(const Browser& b);

// Returns Ok while the HTTP cache keeps what it is given on the disk, or why it does not: its directory did not open,
// or it stopped saving (prStorageStatus).
PrStatus browserCacheStatus(const Browser& b);

// Returns the active tab, or null if there is none.
Tab* PR_NULLABLE browserActiveTab(const Browser& b);

// Presents the frame of the active tab's page, which its compositor made, with the chrome over it. `canvas` is the
// color of the page's canvas. Called on the window's thread (PrLayoutPresentFn).
void browserPresent(Browser& b, const PrDrawPlay* play, PrColor16 canvas);

// Returns the transform from the chrome's px to the window's target pixels: the pixel ratio of the display that the
// window's frame shows on (PrLayoutTargetFn).
PrAffine2 browserTarget(const Browser& b);

// Opens the browser's window once what it shares is open, as the application's start does. The window renders once the
// device is ready, and its close stops the application. Returns false, having stopped the application with a failure,
// if the window cannot be created.
bool browserOpen(Browser& b, PrApp* app);

// Handles an event of the application, as the application's handler does.
void browserEvent(Browser& b, PrApp* app, const PrAppEvent* e);

// Closes the tabs, the window's portals and what the window renders with, as the application's shutdown does before it
// frees what the browser shares.
void browserClose(Browser& b);

} // namespace browser

PR_ASSUME_NONNULL_END
