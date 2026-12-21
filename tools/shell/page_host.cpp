// The page host (page_host.h). It implements lib/html's host callbacks, fetches pages and their resources as a browser
// does, answers the requests for captured URLs from their files, and binds the engine's JavaScript APIs in each page's
// script context.

#include "tools/shell/page_host.h"

#include "pr/ascii.h"
#include "pr/audio_memory.h"
#include "pr/base64.h"
#include "pr/blob_ref.h"
#include "pr/callback.h"
#include "pr/compress_select.h"
#include "pr/count_of.h"
#include "pr/css_presentation.h"
#include "pr/draw_glyph.h"
#include "pr/fetch.h"
#include "pr/fetch_intercept.h"
#include "pr/fetch_select.h"
#include "pr/file.h"
#include "pr/font_bundle.h"
#include "pr/font_set.h"
#include "pr/html_page.h"
#include "pr/html_semantics.h"
#include "pr/html_storage.h"
#include "pr/html_view.h"
#include "pr/http.h"
#include "pr/http_select.h"
#include "pr/image_select.h"
#include "pr/json.h"
#include "pr/layout_style.h"
#include "pr/layout_tree.h"
#include "pr/layout_wheel.h"
#include "pr/mem.h"
#include "pr/net.h"
#include "pr/net_null.h"
#include "pr/net_select.h"
#include "pr/perf.h"
#include "pr/storage_disk.h"
#include "pr/storage_memory.h"
#include "pr/string_ops.h"
#include "pr/task.h"
#include "pr/task_select.h"
#include "pr/thread.h"
#include "pr/time.h"
#include "pr/tls.h"
#include "pr/tls_select.h"
#include "pr/url.h"
#include "pr/url_percent.h"

#include "tools/harness/harness.h"
#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_files.h"
#include "tools/harness/harness_resources.h"
#include "tools/shell/capture_fetcher.h"
#include "tools/shell/document_files.h"
#include "tools/shell/script_engine.h"
#include "tools/shell/server_control.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <functional>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <stdio.h>
#include <string.h>
#include <thread>
#include <vector>

using namespace harness;
using namespace pr;

namespace page_host {

// The capture's wait until setCaptureWait gives another: WPT's reftest protocol, as wptrunner's test-wait.js runs it
// once the page has loaded. It runs as the body of a function called with the page's URL and stopRun.
constexpr const char* kReftestWait = R"js(
const root = document.documentElement;
let observer = null;
function paints() {
    requestAnimationFrame(() => requestAnimationFrame(ready));
}
function ready() {
    if (root && root.classList.contains("reftest-wait")) {
        if (observer === null) {
            observer = new MutationObserver(paints);
            observer.observe(root, {attributes: true});
            root.dispatchEvent(new Event("TestRendered", {bubbles: true}));
        }
        return;
    }
    if (observer !== null)
        observer.disconnect();
    stopRun();
}
if (document.fonts)
    document.fonts.ready.then(paints);
else
    paints();
)js";

struct HostState;

// The clock of the pages, which the agent, the fetchers and the compositors read too (PageHost::clock). On a virtual
// clock (PageHost::useVirtualTime), its time is the virtual clock's, which a task that waits for it moves (virtualNow),
// and its system time is the wall clock of the pages' dates (virtualWallNow). Only the host's thread moves the clock: a
// read on another thread reads where it stands. Each run's virtual clock is a clock of its own, whose times compare
// with no other run's. Otherwise it reads the system's clock.
struct HostClock : PrClock {
    HostState* host;
    std::thread::id thread;     // the host's thread
};

// The clock of the network with sockets on a virtual clock (HostState::socketsClock), whose time is the virtual time
// that the runs have moved through, summed. Only the host's thread moves it, and the network's loop reads it.
struct SocketsClock : PrClock {
    std::atomic<double> elapsed = 0;
    PrClockId id = kPrClockIdNone;
};

// What the engine asks of the host (HostState::shell).
class HostShell final : public ScriptShell {
public:
    HostState* state = nullptr;

    void realmOpened(Page* PR_NULLABLE page, PrJsRealm* realm, PrHtmlPage* PR_NULLABLE htmlPage) override;
    void stopPage(Page* page) override;
    bool sendInput(Page* page, PrStringView events, std::string* error) override;
    bool pastDeadline() override;
    bool waitForModule(double delay) override;
};

struct HostState {
    bool timedOut = false;      // the run passed its timeout, so painting waits for no more of the network

    bool collectAlways = false;             // the engine collects at every safepoint (PageHost::collectAlways)
    HostShell shell;
    std::unique_ptr<ScriptEngine> engine;   // runs the pages' scripts, and the host's own outside any page
    PrDomAgent* agent = nullptr;            // the single event loop that every page runs on
    PrFontSet* fonts = nullptr;
    PrTextFont* font = nullptr;             // the default text font of every page
    PrTextShaper* shaper = nullptr;         // shapes the text of every page
    PrCompressCodecSet* compress = nullptr;
    PrImageCodecSet* images = nullptr;         // decodes the images of every page
    PrMediaCodec* PR_NULLABLE media = nullptr; // reads the media resources of every page, or null
    PrAudioMixer* PR_NULLABLE mixer = nullptr; // plays the audio of every page, or null

    // `renderer` is the renderer that presents the pages, or null, which they draw their canvases with, and `textures`
    // the cache on its device that realizes the pages' images. `rasterizer` draws the pages' content in memory, with
    // images realized in `rasterizerTextures`, for a renderer that draws on a GPU.
    PrDrawRenderer* PR_NULLABLE renderer = nullptr;
    PrDrawRenderer* PR_NULLABLE rasterizer = nullptr;
    PrTextureCache* PR_NULLABLE rasterizerTextures = nullptr;
    PrTextureCache* PR_NULLABLE textures = nullptr;

    float pageGap = 0;          // the space between the pages of a paint for print media, in CSS pixels

    // The pages' local storage and session storage, in memory, which a run's pages share as the pages of one tab do.
    // Each run starts with both empty, so that what a page stores does not depend on the pages that ran before it.
    PrHtmlStorageProvider* PR_NULLABLE localStorage = nullptr;
    PrHtmlStorageProvider* PR_NULLABLE sessionStorage = nullptr;

    // The network that the pages fetch over, which every run shares once the first page opens it. Its loop is a thread
    // of its own with sockets (useNetwork), and otherwise runs on the host's thread (`nullNet`). The host's fetcher
    // answers captured URLs, and passes any other request to the built-in fetcher.
    PrNet* PR_NULLABLE net = nullptr;
    bool nullNet = true;
    PrTls* PR_NULLABLE tls = nullptr;
    PrHttp* PR_NULLABLE http = nullptr;
    PrFetchNetwork* PR_NULLABLE builtin = nullptr;
    PrFetchNetwork* PR_NULLABLE fetcher = nullptr;

    // The built-in fetcher's HTTP cache, which the runs share as a browser under wptrunner keeps its cache from one
    // test to the next, or null without sockets. A server that marks its resources cacheable is asked for each once in
    // a run. The cache is in memory, or on disk in `cacheDirectory` (useDiskCache), where `cacheIo` writes it.
    PrStorage* PR_NULLABLE cache = nullptr;
    std::string cacheDirectory;
    PrTaskPool* PR_NULLABLE cacheIo = nullptr;

    // How the network is opened: with sockets or not, the rules that resolve hosts (addHostRule), and the DER
    // certificates that HTTPS trusts besides the system's (addTrustAnchor), with the views of them that HTTP holds.
    bool sockets = false;
    std::vector<std::pair<std::string, std::string>> hostRules;
    std::vector<std::string> anchors;
    std::vector<PrByteView> anchorViews;

    // What the pages loaded next are served and run with: the captured resources, and the scripts that run in each
    // window they open, before its document's own scripts.
    Captures captures;
    std::vector<std::string> preludes;

    // The script that waits for a captured page to be ready (setCaptureWait).
    std::string captureWait = kReftestWait;

    // The virtual clock that the pages run on, in milliseconds, which advances only when they wait, or when a task
    // waits for it (virtualNow), and the id of the run's clock. Each run starts it at kVirtualStart, with an id of its
    // own. `now` points to it if the clock is virtual, and is null if the pages run on the system's clock. Only the
    // host's thread moves it, and the agent, the fetchers and the compositors read it on other threads too (clock).
    std::atomic<double> virtualTime = 0;
    std::atomic<PrClockId> virtualId = kPrClockIdNone;
    std::atomic<double>* PR_NULLABLE now = nullptr;
    HostClock clock{};

    // The clock of the null network's loop, which stands, since nothing that it runs waits on a timer.
    PrClock* PR_NULLABLE netClock = nullptr;

    // The clock of the network's loop with sockets, which its timers run on: how long a connection stays idle, and how
    // long an exchange waits on its server. With a virtual clock when the network opens, the network runs on the
    // virtual time that the runs move through (moveClock), summed, since the network outlives the runs, so that its
    // timers fall due at the same points of the pages' runs on every machine (`virtualNetwork`). The loop says where
    // the clock stands to the server's control, once the loop has run the timers that fell due by then
    // (reportNetworkTime). Otherwise the network runs on the system's clock.
    SocketsClock socketsClock;
    bool virtualNetwork = false;
    std::atomic<bool> networkMoved = false;     // a task that sees the clock's move is posted to the loop

    // The reads of the virtual clock since the task began or the clock last waited (virtualNow).
    uint32_t clockReads = 0;

    // The tasks that have run in a row since the virtual clock last moved (kBusyTasks).
    uint64_t standingTasks = 0;

    // The server's control (PageHost::setServerControl), and the sleeps of its requests that the run has seen, each
    // with the virtual time at which it ends, and those that the run woke (serverSleeps).
    uint16_t controlPort = 0;
    ServerControl control;
    std::map<uint64_t, double> sleepEnds;
    std::set<uint64_t> wokenSleeps;
    double controlPoll = 1;     // how long the loop waits before it asks the control again (kControlPollFirst)

    // The fetches that the pages had started when the virtual clock last moved (kStallFetches).
    uint64_t fetchesAtMove = 0;

    // The deadline of the run in progress (PageHost::run), on the system's clock, or absent for none, and on the
    // virtual clock, in its milliseconds, or negative for none.
    PrClockTime deadline{};
    double virtualDeadline = -1;

    // How long the virtual clock may still move for the server's sleeps before the run stops, in milliseconds, or a
    // negative number for no bound (PageHost::setTimeout). A browser waits for a server in the system's time, so its
    // timeout bounds the time that it waits on servers; the clock's jumps to the next timer cost nothing in a browser,
    // and the virtual deadline bounds them apart.
    double sleepBudget = -1;

    // The memory output that renders in step with the virtual clock (paceAudio), or null.
    PrAudioOutput* PR_NULLABLE pacedAudio = nullptr;

    // The wall time at which the run started, in milliseconds since the Unix epoch, which the pages' dates count from
    // on a virtual clock (virtualWallNow).
    std::atomic<double> wallStart = 0;
    bool allFrames = false;                     // run every animation frame, rather than the observed ones

    bool verify = false;                        // check each page's presentation after its rendering updates
    bool scripts = true;                        // run the pages' own scripts
    PrVec2 viewport = {800, 600};               // the viewport that the pages load in, in CSS pixels
    uint32_t restyleThreads = 0;                // as in PrDomAgentOptions::restyleThreads
    PrTaskPool* PR_NULLABLE workers = nullptr;  // the owner's threads, which share the pages' work with the loop's

    // The user's preferences that the pages load with.
    PrAppUserPreferences preferences = prAppUserPreferencesDefault();

    // The wake of the host's thread when the loop posts a task to the agent, which a wait for the network sleeps on.
    std::mutex wakeLock;
    std::condition_variable wake;
    bool woken = false;
    uint64_t posts = 0;         // the number of tasks posted to the agent so far, under `wakeLock`

    // True while run waits for fetches that a rendering update started after every page stopped the run.
    bool awaitingRender = false;

    std::vector<std::unique_ptr<Page>> pages;   // every page, including the pages of iframes
};

// An event of the page's input (sendInput), with a copy of its text, and for a wheel, whether it starts a gesture.
struct InputEvent {
    PrAppEvent event;
    std::string text;
    bool gesture = false;
};

// Input that a page sent, which the host dispatches as a task, and then has the engine resolve the promise that
// sendInput returned. The promise belongs to the realm of the window that sent the input, so the input is dropped when
// that window closes (dropInput).
struct PendingInput {
    std::vector<InputEvent> events;
};

struct Page {
    PrJsRealm* PR_NULLABLE realm;  // the realm of the page's window, or null while no window is open
    std::string name;              // what load was given, or the name of the page whose iframe holds the page
    std::string url;               // the URL that the page loads at
    HostState* host;
    PrHtmlPage* htmlPage = nullptr;  // null once destroyed
    bool ok = true;
    bool finished = false;      // the page said it is done (stopRun), and nothing that it waits for matters
    bool requested = false;     // loaded by PageHost::load, rather than an iframe's
    bool closing = false;       // a script closed the page; the run destroys it before its next turn (destroyClosed)
    bool verifyFailed = false;  // the page's presentation failed a check (PageHost::verifyRendering)
    Capture capture = Capture_None;

    // The view that presents the page, created when the page is first painted or sent input and destroyed with the page
    // (closedHtml), and the input that the page sent and the host has yet to dispatch.
    PrHtmlView* PR_NULLABLE view = nullptr;
    PrLayoutCompositor* PR_NULLABLE compositor = nullptr;   // presents the view's scenes, on the host's clock
    std::vector<PendingInput> input = {};
    PrClockTime lastWheel{};        // the time of the last wheel that the host dispatched, or absent before one
    PrVec2 viewport = {800, 600};   // the view's viewport, the host's until a paint gives another

    // True while a print or a paint for print media has left the view laid out in pages over `pageBox`, `pageGap`
    // apart.
    bool paged = false;
    PrLayoutPageBox pageBox{};
    float pageGap = 0;
};

namespace {

// Runs the script file in `realm`, or in the engine's realm outside any page if it is null. Returns false, saying why
// on stderr, if the file cannot be read, or if the script throws outside a window, which reports an author's exception
// to itself.
bool runFile(HostState& s, PrJsRealm* PR_NULLABLE realm, const char* path) {
    PrTextBuffer text = {};
    bool ok = harnessReadFile(&text, path);
    if (ok)
        ok = s.engine->run(realm, prTextBufferView(&text), path) || realm != nullptr;
    else
        fprintf(stderr, "cannot read %s\n", path);
    prTextBufferReset(&text);
    return ok;
}

// The virtual time that the commit of a browsing context's first document takes, in milliseconds, which puts its
// scripts after its time origin.
constexpr double kCommitDuration = 1;

// The virtual time that the commit of a document that replaces one that its browsing context showed takes
// (PrHtmlHost::documentCommitted), in milliseconds: a frame's interval, as a browser takes at least that to replace a
// document and present the new one. A page that navigates again from each load then moves the clock as it would move in
// a browser, instead of loading thousands of documents before a timer that a browser would reach after a few hundred.
constexpr double kNavigationDuration = 1000.0 / 60;

// The virtual clock's time when a run starts, in milliseconds. It is the same in every run, so that the times that
// pages read, and the order of the timers and frames that fall due together, never depend on when the run started: the
// sum of a time and a delay rounds by the time's magnitude.
constexpr double kVirtualStart = 0;

// How far past a run's timeout the virtual clock may move before the run stops (PageHost::setTimeout), in milliseconds.
// A page that waits past it waits on timers without end, as a page that polls for what never comes does, and each poll
// costs the run a fetch, so the bound is the timeout and only the margin that WPT's runner gives a test past it: a test
// that times itself out on its own clock ends before the runner's deadline.
constexpr double kVirtualDeadlineMargin = 5000;

// Returns the number of fetches that the pages have started (prHtmlPageFetchesStarted).
uint64_t fetchesStarted(const HostState& s) {
    uint64_t count = 0;
    for (const std::unique_ptr<Page>& page : s.pages) {
        if (page->htmlPage != nullptr)
            count += prHtmlPageFetchesStarted(page->htmlPage);
    }
    return count;
}

// Returns the virtual clock's time.
PrClockTime virtualTimeOf(const HostState& host) {
    return PrClockTime{host.virtualTime.load(), host.virtualId.load()};
}

// How long a connection of the network with sockets stays open without an exchange, in milliseconds. The server's
// control is told it (reportNetworkTime), so that a server that sees a connection idle for much longer knows that the
// network failed to close it.
constexpr double kIdleTimeout = 30000;

struct NetworkTime {
    HostState* host;
    double elapsed;
};

// Says to the server's control where the network's clock stood when the loop ran its last turn's tasks, on the loop.
// The loop ran the timers that fell due by then after those tasks, so a connection that the network closed for its idle
// time is closed before the server hears of the time.
void sendNetworkTime(void* PR_NULLABLE context) {
    NetworkTime* time = static_cast<NetworkTime*>(context);
    time->host->control.reportTime(time->elapsed, kIdleTimeout);
    delete time;
}

// Reads the network's clock on the loop, and has the loop's next turn say where it stood (sendNetworkTime). A move of
// the clock after the read posts another read.
void reportNetworkTime(void* PR_NULLABLE context) {
    HostState& host = *static_cast<HostState*>(context);
    host.networkMoved = false;
    double elapsed = host.socketsClock.elapsed.load();
    if (host.control.connected())
        prNetPost(host.net, sendNetworkTime, new NetworkTime{.host = &host, .elapsed = elapsed});
}

// Advances the virtual clock by `delay` milliseconds, as the time that the pages' busy tasks take (kBusyTasks), which
// the counts of what the pages do while the clock stands go on through.
void advanceClock(HostState& host, double delay) {
    *host.now += delay;
    if (host.virtualNetwork && delay > 0) {
        host.socketsClock.elapsed.store(host.socketsClock.elapsed.load() + delay);
        if (!host.networkMoved.exchange(true)) {
            prNetClockMoved(host.net);
            prNetPost(host.net, reportNetworkTime, &host);
        }
    }
    if (host.pacedAudio != nullptr)
        prAudioMemoryAdvance(host.pacedAudio, virtualTimeOf(host));
}

// Advances the virtual clock by `delay` milliseconds, and starts the counts of what the pages do while it stands again
// (kStallFetches, kBusyTasks).
void moveClock(HostState& host, double delay) {
    host.fetchesAtMove = fetchesStarted(host);
    host.standingTasks = 0;
    advanceClock(host, delay);
}

void committedHtml(void* context, PrHtmlPage*, bool replaces) {
    Page* page = static_cast<Page*>(context);
    moveClock(*page->host, replaces ? kNavigationDuration : kCommitDuration);
}

// The reads of the virtual clock in one task past which the task is taken to wait for the clock to move, as a script
// that loops until some time has passed does, and how far each read past them moves the clock, in milliseconds. A task
// that reads the clock a few times sees it stand. One that waits on it sees it move by its reads alone, as a browser's
// clock moves by the time that the reads take, so that how long the task waits, and what it reads, are the same on
// every machine.
constexpr uint32_t kBusyClockReads = 1000;
constexpr double kBusyClockRead = 0.001;

// The tasks that may run in a row while the virtual clock stands before the pages are taken to keep their event loop
// busy, as a chain of timers that each set the next with no delay does, and how far each task past them moves the
// clock, in milliseconds. A browser takes time for each task, so its clock moves under such a chain, and the timers
// that the pages wait for, such as their harness's timeout, fall due. A clock that moves only for waits would stand
// until the deadline on the system's clock.
constexpr uint32_t kBusyTasks = 1000;
constexpr double kBusyTask = 1;

// Returns the virtual clock's time. A task that waits for the clock to move would wait forever on a clock that moves
// only between tasks, so past kBusyClockReads reads in a task, each read moves the clock (kBusyClockRead).
PrClockTime virtualNow(HostState& host, const HostClock& clock) {
    if (std::this_thread::get_id() != clock.thread)
        return virtualTimeOf(host);
    if (++host.clockReads > kBusyClockReads)
        moveClock(host, kBusyClockRead);
    return virtualTimeOf(host);
}

// Starts counting the reads of the virtual clock again (virtualNow), as a task begins or the clock waits.
void resetClockReads(HostState& host) {
    host.clockReads = 0;
}

// Returns the wall clock's time on a virtual clock: the run's start (HostState::wallStart) and the virtual time since.
// A read counts as a read of the virtual clock (virtualNow), so a script that waits on dates in a loop moves the clock
// as one that waits on the virtual clock does.
PrTimeSystem virtualWallNow(HostState& host, const HostClock& clock) {
    double elapsed = virtualNow(host, clock).milliseconds - kVirtualStart;
    return prTimeSystemFromUnixMilliseconds(host.wallStart.load() + elapsed);
}

bool sleepMilliseconds(double delay) {
    prThreadSleep(delay);
    return true;
}

// The most times that a paint paints again with the responses to the fetches that its paint before started.
constexpr uint32_t kMaxPaintPasses = 4;

// The longest that a paint waits for the network to answer the fetches that it started, in milliseconds of the system's
// time.
constexpr double kPaintNetworkWait = 10000;

// The most bytes that the HTTP cache keeps.
constexpr uint64_t kCacheBytes = 64 * 1024 * 1024;

// Waits `delay` milliseconds. On the system's clock it sleeps. On a virtual clock it returns at once and advances the
// clock by `delay`.
bool waitMilliseconds(HostState& host, double delay) {
    if (host.now == nullptr)
        return sleepMilliseconds(delay);
    moveClock(host, delay);
    resetClockReads(host);
    return true;
}

// Runs the network's loop on the host's thread, if it runs there.
void runNetwork(HostState& s) {
    if (s.net != nullptr && s.nullNet)
        prNetNullRun(s.net);
}

// Wakes the host's thread when a task is posted to the agent, as the loop does with each response.
void wakeHost(void* PR_NULLABLE context) {
    HostState& s = *static_cast<HostState*>(context);
    std::lock_guard<std::mutex> lock(s.wakeLock);
    s.woken = true;
    ++s.posts;
    s.wake.notify_all();
}

// Returns the number of tasks posted to the agent so far.
uint64_t postsOf(HostState& s) {
    std::lock_guard<std::mutex> lock(s.wakeLock);
    return s.posts;
}

// Returns true if the network's loop delivered something to the pages in a turn that began after the call: what a
// server sent before it began to sleep, which the loop reads in the turn after it arrives. The loop reads the sockets
// that are ready in each of its turns, and the second post runs in a turn that began after the first returned.
bool networkDelivers(HostState& s) {
    uint64_t posts = postsOf(s);
    prNetPostBlocking(s.net, [](void* PR_NULLABLE) {}, nullptr);
    prNetPostBlocking(s.net, [](void* PR_NULLABLE) {}, nullptr);
    return postsOf(s) != posts;
}

// Sleeps until the loop posts a task to the agent, or until `deadline` on the system's clock, or for ever if `deadline`
// is absent. Returns false if the deadline passed first.
bool waitForWake(HostState& s, PrClockTime deadline) {
    std::unique_lock<std::mutex> lock(s.wakeLock);
    if (prClockTimeIsNone(deadline)) {
        s.wake.wait(lock, [&] { return s.woken; });
    } else {
        double left = deadline - prClockNow(systemClock());
        s.wake.wait_for(lock, std::chrono::duration<double, std::milli>(left > 0 ? left : 0), [&] { return s.woken; });
    }
    bool woken = s.woken;
    s.woken = false;
    return woken;
}

// Returns true while a page's document or a resource of a page is being fetched.
bool fetching(const HostState& s) {
    for (const std::unique_ptr<Page>& page : s.pages) {
        PrHtmlPage* context = page->htmlPage;
        if (context != nullptr && prHtmlPageIsFetching(context))
            return true;
    }
    return false;
}

// What starts each line on stderr that says that the system's time decided some of what the pages did: the deadline on
// the system's clock. A runner re-runs such a run to tell whether its result holds (tools/suite/corpus.py, timing).
constexpr const char* kTimingPrefix = "timing: ";

// How many fetches the pages may start while the virtual clock stands, or moves only by their busy tasks (kBusyTasks),
// before the run ends as a deadline ends it. Each fetch stands the clock until it is answered, so pages that fetch
// without end, as a script that polls a server for a result that never comes does, would otherwise wait for the
// deadline on the system's clock. The count, unlike that deadline, is the same in every run.
constexpr uint64_t kStallFetches = 1000;

// How long the loop waits, in milliseconds of the system's time, before it asks a server's control again while the
// pages wait for the server and the server has not said that each of their requests sleeps: the first wait, which
// doubles after each answer that moves nothing, up to the last. How long the loop takes to see a sleep changes when the
// clock moves in the system's time, and not where it moves to.
constexpr double kControlPollFirst = 1;
constexpr double kControlPollLast = 16;

// Returns how many of the pages' exchanges the limits on connections hold back (prHttpWaitingCount).
uint32_t httpWaiting(HostState& s) {
    if (s.http == nullptr)
        return 0;
    struct Ask {
        const PrHttp* http;
        uint32_t waiting;
    } ask{.http = s.http, .waiting = 0};
    prNetPostBlocking(s.net, [](void* PR_NULLABLE context) {
        Ask* ask = static_cast<Ask*>(context);
        ask->waiting = prHttpWaitingCount(ask->http);
    }, &ask);
    return ask.waiting;
}

// Returns the number of fetches on the network (prFetchNetworkFetchCount): those that the pages wait for, and those
// that outlive what started them, as a keepalive request outlives its document and its window.
uint32_t networkFetches(const HostState& s) {
    return s.fetcher != nullptr ? prFetchNetworkFetchCount(s.fetcher) : 0;
}

// Returns the number of fetches in flight: those that the pages wait for (prHtmlPageFetchCount), or the network's if it
// runs more, as it does for a fetch that no page waits for any more.
uint32_t fetchCount(const HostState& s) {
    uint32_t count = 0;
    for (const std::unique_ptr<Page>& page : s.pages) {
        if (page->htmlPage != nullptr)
            count += prHtmlPageFetchCount(page->htmlPage);
    }
    return std::max(count, networkFetches(s));
}

// Asks the server's control (PageHost::setServerControl) whether each request that the pages wait for sleeps on
// purpose, or ended with its response short and sends nothing more. If so, returns true with the virtual time at which
// the first of the sleeps ends, or infinity if none sleeps: a sleep ends as long after the virtual time at which the
// loop first saw it as it asked to sleep. The clock stands while the server handles any request otherwise, as it does
// for a request that the server has not received or whose response is on its way, which the fetches that the server
// does not list are, except those that the limits on connections hold back behind the sleeps and the stalls. A sleep
// that the loop woke and that the server still lists is on its way to its response.
bool serverSleeps(HostState& s, double* end) {
    ServerRequests requests;
    if (!s.control.ask(&requests) || requests.busy != 0 || (requests.sleeps.empty() && requests.stalls.empty()) ||
            requests.sleeps.size() + requests.stalls.size() + httpWaiting(s) < fetchCount(s))
        return false;
    *end = std::numeric_limits<double>::infinity();
    for (const ServerSleep& sleep : requests.sleeps) {
        auto [found, added] = s.sleepEnds.try_emplace(sleep.id, *s.now + sleep.milliseconds);
        if (s.wokenSleeps.count(sleep.id) != 0)
            return false;
        *end = std::min(*end, found->second);
    }
    return true;
}

// Wakes each sleep of the server's requests that the pages wait for, at once, which a paint that waits for its own
// fetches does once the run is over: the clock no longer moves, and a response that the server delays on purpose
// arrives as it would once the delay passed.
void wakeServerSleeps(HostState& s) {
    ServerRequests requests;
    if (!s.control.connected() || !s.control.ask(&requests))
        return;
    for (const ServerSleep& sleep : requests.sleeps) {
        if (s.wokenSleeps.insert(sleep.id).second)
            s.control.wake(sleep.id);
    }
}

// Says on stderr that the run passed its deadline on the system's clock, with what the pages waited for then: the
// fetches in flight, and what the server's control said of them.
void reportDeadline(HostState& s) {
    std::string waits = std::to_string(fetchCount(s)) + " fetches in flight";
    ServerRequests requests;
    if (s.control.connected() && s.control.ask(&requests)) {
        waits += ", of which the server handles " + std::to_string(requests.busy) + ", sleeps on " +
            std::to_string(requests.sleeps.size()) + " and ended " + std::to_string(requests.stalls.size()) + " short";
        for (const std::string& target : requests.busyTargets)
            waits += "; handles " + target;
        for (const ServerSleep& sleep : requests.sleeps)
            waits += "; sleeps on " + sleep.target;
        for (const std::string& target : requests.stalls)
            waits += "; ended short " + target;
    }
    for (const std::unique_ptr<Page>& page : s.pages) {
        if (page->htmlPage == nullptr)
            continue;
        std::vector<PrStringView> urls(prHtmlPageFetchUrls(page->htmlPage, nullptr, 0));
        prHtmlPageFetchUrls(page->htmlPage, urls.data(), uint32_t(urls.size()));
        for (PrStringView url : urls)
            waits += "; waits for " + std::string(url.data, url.size);
    }
    fprintf(stderr, "%stheir run passed its deadline on the system's clock, at %.0f ms on the virtual clock, with %s\n",
        kTimingPrefix, s.now != nullptr ? *s.now - kVirtualStart : 0.0, waits.c_str());
}

// Wakes each sleep that the loop has seen whose end the virtual clock has reached, or each of them if `all`. Returns
// true if it woke one.
bool wakeSleeps(HostState& s, bool all) {
    bool woke = false;
    for (const auto& [id, end] : s.sleepEnds) {
        if ((all || end <= *s.now) && s.wokenSleeps.insert(id).second) {
            s.control.wake(id);
            woke = true;
        }
    }
    return woke;
}

// Returns true if the pages wait for a server to answer: the network's loop runs apart from the host's thread, and a
// fetch is in flight, one that a page waits for, or with `all`, any on the network, as a keepalive request that
// outlives its window is. The virtual clock stands while they wait, so that a server answers before any timer is due,
// unless the server says that it sleeps on purpose (serverSleeps).
bool waitsForNetwork(const HostState& s, bool all) {
    return !s.nullNet && (fetching(s) || (all && networkFetches(s) != 0));
}

// The engine's wait for what a module waits on: the network while a page fetches, with the pages' clock standing, and
// otherwise a timer, on the pages' clock. A network that runs on the host's thread answers as it runs. The wait stops
// once it would pass the run's deadline (PageHost::run), on the system's clock or the virtual one.
bool waitForModule(void* context, double delay) {
    HostState& s = *static_cast<HostState*>(context);
    if (!fetching(s)) {
        if (delay < 0)
            return true;
        if (s.now != nullptr && s.virtualDeadline >= 0 && *s.now + delay > s.virtualDeadline)
            return false;
        waitMilliseconds(s, delay);
    } else if (s.nullNet) {
        runNetwork(s);
    } else {
        waitForWake(s, s.deadline);
    }
    return prClockTimeIsNone(s.deadline) || prClockNow(systemClock()) < s.deadline;
}

// Returns the path's segments, each percent-encoded as a URL's path segment, each after a '/'. A Windows drive, such as
// C:, stays as a file URL spells it (rfc 8089).
std::string encodedPath(const std::filesystem::path& relative) {
    std::string path;
    for (const std::filesystem::path& segment : relative) {
        std::string text = segment.string();
        if (segment == relative.root_directory())
            continue;
        if (relative.has_root_name() && segment == relative.root_name()) {
            path += '/' + text;
            continue;
        }
        PrStringView input{text.data(), text.size()};
        PrUrlPercentEncodeSet set = PrUrlPercentEncodeSet_Component;
        std::string encoded(prUrlPercentEncode(input, set, nullptr, 0), '\0');
        prUrlPercentEncode(input, set, encoded.data(), encoded.size());
        path += '/' + encoded;
    }
    return path;
}

// Returns the file: URL of the page at `path`. A path that starts with a Windows drive is absolute, including under
// Node.js on Windows, where a WebAssembly program's paths are the host's but std::filesystem knows no drives.
std::string urlOfPath(const std::filesystem::path& path) {
    std::string text = path.generic_string();
    if (text.size() >= 3 && prAsciiIsLetter(text[0]) && text[1] == ':' && text[2] == '/')
        return "file:///" + text.substr(0, 2) + encodedPath(std::filesystem::path(text.substr(2)).lexically_normal());
    return "file://" + encodedPath(std::filesystem::absolute(path).lexically_normal());
}

// Returns true if `location` is an absolute URL rather than a path. A scheme of one letter is a drive's.
bool isUrl(const std::string& location) {
    PrUrl* url = nullptr;
    bool parsed = prUrlCreate(location, nullptr, PrCharset_Utf8, &url) == PrStatus_Ok;
    bool absolute = parsed && prUrlScheme(url).size > 1;
    prUrlDestroy(url);
    return absolute;
}

PrHtmlHost startPage(HostState& host, const std::string& name, const std::string& url);

// Starts an iframe's browsing context, under the name of the page that holds it. The engine gives it a realm of its
// own.
void startFrame(void* context, PrHtmlPage*, PrHtmlHost* child) {
    Page* run = static_cast<Page*>(context);
    *child = startPage(*run->host, run->name, std::string());
}

// Drops the input that the page's window sent and the host has yet to dispatch, with the engine's promises of it and of
// the window's pending TestUtils.gc() calls, while the window's realm still exists.
void dropInput(Page* page) {
    page->input.clear();
    if (page->host->engine != nullptr)
        page->host->engine->dropPromises(page);
}

// Called before the page's window closes, when a navigation replaces the window or the page is destroyed. The window's
// realm goes with it, and so does the input that the window sent.
void windowClosedHtml(void* context, PrHtmlPage*) {
    Page* page = static_cast<Page*>(context);
    dropInput(page);
    page->realm = nullptr;
}

// Destroys the view and the compositor with the page, whoever destroys it: the host, or the engine for an iframe's page
// that its element or its parent's destruction discards.
void closedHtml(void* context, PrHtmlPage*) {
    Page* page = static_cast<Page*>(context);
    prHtmlViewDestroy(page->view);
    page->view = nullptr;
    prLayoutCompositorDestroy(page->compositor);
    page->compositor = nullptr;
    page->htmlPage = nullptr;
}

// Opens a page for every new top-level browsing context that a script or a hyperlink asks for, with no popup blocker,
// as wptrunner configures a browser. The new Page reports under the name of the page that opened it.
PrHtmlPage* PR_NULLABLE openWindowHtml(void* context, PrHtmlPage*, const PrHtmlWindowOpening* opening) {
    Page* opener = static_cast<Page*>(context);
    HostState& s = *opener->host;
    PrStringView url = prHtmlWindowOpeningUrl(opening);
    PrHtmlHost host = startPage(s, opener->name, std::string(url.data, url.size));
    Page& run = *static_cast<Page*>(host.context);
    PrHtmlHost scripted = s.engine->host(host, s.scripts);
    PrHtmlPage* page = prHtmlPageOpen(&scripted, opening);
    prHtmlPageSetUserPreferences(page, &s.preferences);
    prHtmlPageSetViewport(page, run.viewport);
    return page;
}

// Marks the page closed. The run destroys it after the task that closed it returns (destroyClosed).
void closeWindowHtml(void* context, PrHtmlPage*) {
    static_cast<Page*>(context)->closing = true;
}

// Destroys the pages that scripts closed. Their Page records stay in `pages`.
void destroyClosed(HostState& s) {
    for (const std::unique_ptr<Page>& page : s.pages) {
        if (!page->closing || page->htmlPage == nullptr)
            continue;
        page->closing = false;
        prHtmlPageDestroy(page->htmlPage);
    }
}

// Reports how a requested page's load ended. A failure fails the page, and so does an XML document that is not
// well-formed, which holds the parsererror element that explains why.
void loadedHtml(void* context, PrHtmlPage* htmlPage, PrStatus status) {
    Page* run = static_cast<Page*>(context);
    if (!run->requested)
        return;
    if (status != PrStatus_Ok) {
        PrStringView name = prStatusName(status);
        fprintf(stderr, "%s: HTML load failed: %.*s\n", run->name.c_str(), int(name.size), name.data);
        run->ok = false;
    }
    PrDomElement* element = prDomDocumentElement(prHtmlWindowDocument(prHtmlPageWindow(htmlPage)));
    if (element != nullptr && prDomElementNamespace(element) == PrDomNamespace_Other) {
        if (prDomElementLocalName(element) == "parsererror") {
            PrRawString message = prDomNodeTextContent(prDomElementAsNode(element));
            PrStringView view = prRawStringView(&message);
            fprintf(stderr, "%s: %.*s\n", run->name.c_str(), int(view.size), view.data);
            prRawStringReset(&message);
            run->ok = false;
        }
    }
    // A captured page runs the capture's wait once it has loaded, which says that the page is ready by calling stopRun,
    // the last argument that it is given. The run stops at the page's next rendering update, after the update's
    // animations, where WebDriver takes a screenshot (webdriver2/#take-screenshot), so that the capture shows what the
    // page changed as it became ready, as an animation's sample of a value that the page then set.
    const std::string& wait = run->host->captureWait;
    if (run->capture == Capture_Wait && run->ok && run->realm != nullptr) {
        std::string waiter = "(function (captureUrl, stopRun) {\n" + wait +
            "\n}).call(window, location.href, () => requestAnimationFrame(() => stopRun()));";
        run->ok = run->host->engine->run(run->realm, waiter, "capture-wait") && run->ok;
    }
}

// Checks the page's presentation, which is up to date, and writes its first failure to stderr.
void verifyRender(Page* run, PrCssPresentation* presentation) {
    if (run->verifyFailed)
        return;
    PrRawString report{};
    if (!prCssPresentationVerify(presentation, &report)) {
        run->verifyFailed = true;
        PrStringView what = prRawStringView(&report);
        fprintf(stderr, "%s: presentation verify: %.*s\n", run->name.c_str(), int(what.size), what.data);
    }
    prRawStringReset(&report);
}

// Checks the layout of the page's printed pages (prLayoutTreeVerify), which is up to date, apart from the checks of its
// presentation that its rendering updates make. Writes the first failure to stderr.
void verifyPrint(Page* run, PrCssPresentation* presentation) {
    PrLayoutTreeDifference difference{};
    if (!prLayoutTreeVerify(prCssPresentationTree(presentation), &difference)) {
        run->verifyFailed = true;
        PrStringView what = prRawStringView(&difference.what);
        fprintf(stderr, "%s: print verify: %.*s\n", run->name.c_str(), int(what.size), what.data);
    }
    prRawStringReset(&difference.what);
}

void renderedHtml(void* context, PrHtmlPage* htmlPage) {
    if (PrCssPresentation* presentation = prHtmlPagePresentation(htmlPage))
        verifyRender(static_cast<Page*>(context), presentation);
}

// Makes the host's clock (HostClock), for pages on the calling thread.
void makeClock(HostState& s) {
    s.clock.destroyFn = [](PrClock*) {};
    s.clock.nowFn = [](const PrClock* clock) {
        const HostClock& host = *static_cast<const HostClock*>(clock);
        return host.host->now != nullptr ? virtualNow(*host.host, host) : prClockNow(systemClock());
    };
    s.clock.systemNowFn = [](const PrClock* clock) {
        const HostClock& host = *static_cast<const HostClock*>(clock);
        return host.host->now != nullptr ? virtualWallNow(*host.host, host) : prClockSystemNow(systemClock());
    };
    s.clock.host = &s;
    s.clock.thread = std::this_thread::get_id();
}

// Opens the network, and the fetchers over it, if no page has yet. On the build's network, HTTP resolves hosts by the
// host's rules and trusts its anchors.
void openNetwork(HostState& s) {
    if (s.net != nullptr)
        return;
    if (s.sockets) {
        s.virtualNetwork = s.now != nullptr;
        PrClock* clock = systemClock();
        if (s.virtualNetwork) {
            s.socketsClock.destroyFn = [](PrClock*) {};
            s.socketsClock.nowFn = [](const PrClock* clock) {
                const SocketsClock& sockets = *static_cast<const SocketsClock*>(clock);
                return PrClockTime{sockets.elapsed.load(), sockets.id};
            };
            // What the network reads of the system's time, as a certificate's validity, is the system's.
            s.socketsClock.systemNowFn = [](const PrClock*) { return prClockSystemNow(systemClock()); };
            s.socketsClock.id = prClockIdNew();
            clock = &s.socketsClock;
        }
        s.net = prNetCreate(PrNetBackend_Default, clock);
        s.nullNet = false;
        s.tls = prTlsCreate(PrTlsBackend_Default, s.net);
        std::vector<PrHttpHostRule> rules;
        for (const auto& [host, target] : s.hostRules)
            rules.push_back({.host = host, .target = target});
        s.anchorViews.clear();
        for (const std::string& anchor : s.anchors)
            s.anchorViews.push_back(prStringBytes(anchor));
        PrHttpDesc http{
            .net = s.net,
            .tls = s.tls,
            .anchors = s.anchorViews.data(),
            .anchorCount = uint32_t(s.anchorViews.size()),
            .hostRules = rules.data(),
            .hostRuleCount = uint32_t(rules.size()),
            .idleTimeout = kIdleTimeout,
        };
        s.http = prHttpCreate(PrHttpBackend_Default, &http);
        if (!s.cacheDirectory.empty()) {
            s.cacheIo = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
            PrStorageDiskDesc disk{
                .directory = s.cacheDirectory,
                .limitBytes = kCacheBytes,
                .pool = s.cacheIo,
                .clock = systemClock(),
            };
            if (prStorageDiskCreate(&disk, &s.cache) != PrStatus_Ok)
                fprintf(stderr, "cannot open the cache in %s\n", s.cacheDirectory.c_str());
        }
        if (s.cache == nullptr)
            s.cache = prStorageMemoryCreate(kCacheBytes, PrStorageEviction_LeastRecentlyUsed, systemClock());
    }
    if (s.net == nullptr) {
        s.netClock = prClockManualCreate(0, PrTimeSystem{});
        s.net = prNetNullCreate(s.netClock);
        s.nullNet = true;
    }
    // A fetch's moments are measured on the pages' clock, as their times are. The fetcher that intercepts measures on
    // the clock of the fetcher that it passes requests to.
    PrFetchNetworkDesc builtin{
        .net = s.net,
        .clock = &s.clock,
        .http = s.http,
        .fs = systemFiles(),
        .compress = s.compress,
        .cache = s.cache,
    };
    s.builtin = prFetchNetworkCreate(PrFetchNetworkBackend_Default, &builtin);
    s.fetcher = s.captures.fetcher(s.net, s.builtin);
}

// Frees the network and its fetchers. The browsing contexts are gone, and the cancels of their fetches were posted
// before this.
void closeNetwork(HostState& s) {
    if (s.net == nullptr)
        return;
    auto destroyOnLoop = [&] {
        prFetchNetworkDestroy(s.fetcher);
        prFetchNetworkDestroy(s.builtin);
        prHttpDestroy(s.http);
    };
    prNetPostBlocking(s.net, PR_SCOPED_CALLBACK(destroyOnLoop));
    prTlsDestroy(s.tls);
    prNetDestroy(s.net);
    prClockDestroy(s.netClock);
    s.netClock = nullptr;
    prStorageDestroy(s.cache);
    s.cache = nullptr;
    prTaskPoolDestroy(s.cacheIo);
    s.cacheIo = nullptr;
    s.fetcher = nullptr;
    s.builtin = nullptr;
    s.http = nullptr;
    s.tls = nullptr;
    s.net = nullptr;
}

// Starts a page, and returns the host of the browsing context that it runs in, before the engine runs its scripts.
PrHtmlHost startPage(HostState& state, const std::string& name, const std::string& url) {
    openNetwork(state);
    state.pages.push_back(std::make_unique<Page>(Page{nullptr, name, url, &state}));
    Page* run = state.pages.back().get();
    run->viewport = state.viewport;
    PrHtmlHost host = prHtmlHostDefault(nullptr);
    host.context = run;
    host.agent = state.agent;
    host.font = state.font;
    host.shaper = state.shaper;
    host.images = state.images;
    host.media = state.media;
    host.mixer = state.mixer;
    host.renderer = state.renderer;
    host.rasterizer = state.rasterizer;
    host.rasterizerTextures = state.rasterizerTextures;
    host.textures = state.textures;
    host.compress = state.compress;
    host.fetcher = state.fetcher;
    host.localStorage = state.localStorage;
    host.sessionStorage = state.sessionStorage;
    // On a virtual clock, which no one watches unless the host shows animations, a page runs only the animation frames
    // that are observed.
    host.clock = &state.clock;
    if (state.now != nullptr) {
        host.documentCommitted = committedHtml;
        host.animationFrames = state.allFrames ? PrHtmlAnimationFrames_All : PrHtmlAnimationFrames_Observed;
    }
    host.frame = startFrame;
    host.openWindow = openWindowHtml;
    host.closeWindow = closeWindowHtml;
    host.windowClosed = windowClosedHtml;
    host.closed = closedHtml;
    host.loaded = loadedHtml;
    if (state.verify)
        host.rendered = renderedHtml;
    return host;
}

// Returns the named key that has the name of UI Events `name`, or else the printable key of its single ASCII character,
// or PrAppKey_Unknown.
PrAppKey keyNamed(const std::string& name) {
    for (uint32_t key = PrAppKey_Left; key <= PrAppKey_F20; ++key) {
        if (prAppKeyName(PrAppKey(key)) == name)
            return PrAppKey(key);
    }
    if (name.size() == 1 && uint8_t(name[0]) < 128)
        return PrAppKey(prAsciiUpper(name[0]));
    return PrAppKey_Unknown;
}

// Returns the code that has the name of UI Events `name`, or PrAppKeyCode_Unidentified.
PrAppKeyCode codeNamed(const std::string& name) {
    for (uint32_t code = 0; code < PrAppKeyCode_Count; ++code) {
        if (prAppKeyCodeName(PrAppKeyCode(code)) == name)
            return PrAppKeyCode(code);
    }
    return PrAppKeyCode_Unidentified;
}

// Reads one event of sendInput's list, at `value` of `json`, into `out`. Returns false if it is not an object of a
// known type.
bool readInputEvent(const PrJson* json, PrJsonValueIndex value, InputEvent* out) {
    auto string = [&](const char* name) {
        PrStringView text = prJsonString(json, prJsonMember(json, value, name));
        return text.data != nullptr ? std::string(text.data, text.size) : std::string();
    };
    auto number = [&](const char* name) {
        PrJsonValueIndex field = prJsonMember(json, value, name);
        return prJsonKind(json, field) == PrJsonKind_Number ? prJsonNumber(json, field, 0) : 0.0;
    };
    struct Kind {
        const char* name;
        PrAppEventKind kind;
    };
    constexpr Kind kKinds[] = {
        {"pointerMove", PrAppEventKind_PointerMove}, {"pointerDown", PrAppEventKind_PointerDown},
        {"pointerUp", PrAppEventKind_PointerUp},     {"pointerCancel", PrAppEventKind_PointerCancel},
        {"scroll", PrAppEventKind_Scroll},
        {"keyDown", PrAppEventKind_KeyDown},         {"keyUp", PrAppEventKind_KeyUp},
        {"text", PrAppEventKind_Text},
    };
    std::string type = string("type");
    const Kind* kind = nullptr;
    for (const Kind& candidate : kKinds) {
        if (type == candidate.name)
            kind = &candidate;
    }
    if (kind == nullptr)
        return false;
    PrAppEvent& event = out->event;
    event = PrAppEvent{};
    event.kind = kind->kind;
    event.modifiers = PrAppModifierFlags(number("modifiers"));
    PrVec2 position{float(number("x")), float(number("y"))};
    switch (event.kind) {
        case PrAppEventKind_Scroll:
            event.scroll = {.position = position, .delta = {float(number("deltaX")), float(number("deltaY"))}};
            break;
        case PrAppEventKind_KeyDown:
        case PrAppEventKind_KeyUp:
            event.keyboard = {.key = keyNamed(string("key")), .code = codeNamed(string("code"))};
            break;
        case PrAppEventKind_Text:
            break;
        default: {
            std::string pointerType = string("pointerType");
            PrAppPointerType device = PrAppPointerType_Mouse;
            if (pointerType == "pen")
                device = PrAppPointerType_Pen;
            else if (pointerType == "touch")
                device = PrAppPointerType_Touch;
            // A pointer is primary unless the event says otherwise.
            PrJsonKind primary = prJsonKind(json, prJsonMember(json, value, "primary"));
            bool isPrimary = prJsonMember(json, value, "primary") == kPrJsonMissing || primary == PrJsonKind_True ||
                (primary == PrJsonKind_Number && number("primary") != 0);
            event.pointer = {
                .position = position,
                .button = uint8_t(number("button")),
                .type = device,
                .primary = isPrimary,
                .clicks = 1,
                .id = uint32_t(number("pointerId")),
                .pressure = float(number("pressure")),
                .tilt = {float(number("tiltX")), float(number("tiltY"))},
                .twist = float(number("twist")),
                .contactSize = {float(number("width")), float(number("height"))},
            };
            break;
        }
    }
    out->text = string("text");
    out->gesture = prJsonKind(json, prJsonMember(json, value, "gesture")) == PrJsonKind_True;
    return true;
}

// Starts what pages run on: the script engine, the event loop, and the clock. The pages' dates start at the system's
// time, as pages expect. The network outlives the run.
void startRun(HostState& s) {
    s.shell.state = &s;
    s.virtualTime = kVirtualStart;
    s.virtualId = prClockIdNew();
    s.engine = std::make_unique<ScriptEngine>(&s.shell, &s.clock);
    if (s.collectAlways)
        s.engine->collectAlways();
    s.deadline = prClockTimeNone();
    s.virtualDeadline = -1;
    s.sleepBudget = -1;
    PrDomAgentOptions options = prDomAgentOptionsDefault();
    options.restyleThreads = s.restyleThreads;
    options.restylePool = s.workers;
    s.agent = prDomAgentCreate(&s.clock, &options);
    prDomAgentSetWake(s.agent, wakeHost, &s);
    resetClockReads(s);
    // The sleeps of the last run's requests end, whatever they wait for, so that the server does not hold them.
    if (s.now != nullptr)
        wakeSleeps(s, true);
    s.sleepEnds.clear();
    s.wokenSleeps.clear();
    s.fetchesAtMove = 0;
    if (s.controlPort != 0 && !s.control.connected())
        s.control.connect(s.controlPort);
    // The last run's pages are gone, and with them the sources that ran the output, which stopped, so it starts again
    // on this run's clock.
    if (s.pacedAudio != nullptr)
        prAudioMemoryAdvance(s.pacedAudio, virtualTimeOf(s));
    s.wallStart = prTimeSystemToUnixMilliseconds(prClockSystemNow(systemClock()));
    s.awaitingRender = false;
    PrHtmlStorageProviderDesc storage{.quotaBytes = kPrHtmlStorageQuotaBytes};
    s.localStorage = prHtmlStorageProviderCreate(&storage);
    s.sessionStorage = prHtmlStorageProviderCreate(&storage);
}

// Closes every page and frees what startRun started. A page that is destroyed cancels its fetches, so that the loop
// posts nothing more to it. The engine is destroyed before the pages, because the finalizers of its objects reach their
// windows.
void stopRun(HostState& s) {
    for (const std::unique_ptr<Page>& page : s.pages)
        dropInput(page.get());
    s.engine.reset();
    for (const std::unique_ptr<Page>& page : s.pages)
        prHtmlPageDestroy(page->htmlPage);
    prHtmlStorageProviderDestroy(s.localStorage);
    prHtmlStorageProviderDestroy(s.sessionStorage);
    s.localStorage = nullptr;
    s.sessionStorage = nullptr;
    // The loop runs the cancels of the fetches that the browsing contexts dropped.
    runNetwork(s);
    s.pages.clear();
    prDomAgentSetWake(s.agent, nullptr, nullptr);
    prDomAgentDestroy(s.agent);
    s.agent = nullptr;
}

// Returns the view that presents the page, making it the first time.
PrHtmlView* viewOf(Page* page) {
    if (page->view == nullptr) {
        PrLayoutCompositorDesc compositor{.clock = &page->host->clock};
        page->compositor = prLayoutCompositorCreate(&compositor);
        PrHtmlViewDesc desc{.page = page->htmlPage, .compositor = page->compositor};
        page->view = prHtmlViewCreate(&desc);
        prHtmlViewSetCaretHidden(page->view, true);
        prHtmlViewSetViewport(page->view, page->viewport);
    }
    return page->view;
}

// Returns the page of the top-level browsing context whose frame tree holds `page`, which is the page itself for a
// top-level one, or null if no page of the run holds it.
Page* PR_NULLABLE topPageOf(HostState& s, Page* page) {
    PrHtmlWindow* top = prHtmlPageWindow(page->htmlPage);
    while (PrHtmlWindow* parent = prHtmlWindowParent(top))
        top = parent;
    for (const std::unique_ptr<Page>& held : s.pages) {
        if (held->htmlPage != nullptr && prHtmlPageWindow(held->htmlPage) == top)
            return held.get();
    }
    return nullptr;
}

// Dispatches one event of a host's input to the page, through the view of its top-level browsing context, as an
// automation's actions in a frame reach the window that shows it: a position in a frame's viewport is mapped to the
// view's. Brings the compositor up to date first, as a browser's holds the page's last frame when the event arrives,
// and after a move, runs the rendering update that hovers what is under the pointer.
void dispatchEvent(HostState& s, Page* page, const PrAppEvent& event) {
    Page* top = page->htmlPage != nullptr ? topPageOf(s, page) : nullptr;
    if (top == nullptr)
        return;
    PrHtmlView* view = viewOf(top);
    prHtmlViewFlush(view);
    PrAppEvent shown = event;
    PrVec2 position{};
    if (prAppEventPosition(&event, &position)) {
        if (!prHtmlViewMapFromWindow(view, prHtmlPageWindow(page->htmlPage), position, &position))
            return;
        prAppEventSetPosition(&shown, position);
    }
    prHtmlViewEvent(view, &shown);
    if (event.kind == PrAppEventKind_PointerMove)
        prHtmlViewFlush(view);
    s.engine->checkpoint();
}

// Dispatches the input that the pages sent through their views, as a task, and resolves each sendInput's promise.
// Returns true if there was input.
bool dispatchInput(HostState& s) {
    bool any = false;
    for (size_t at = 0; at < s.pages.size(); ++at) {
        Page* page = s.pages[at].get();
        while (!page->input.empty()) {
            any = true;
            PendingInput pending = std::move(page->input.front());
            page->input.erase(page->input.begin());
            // A wheel that starts a gesture, as the first of an automation's action sequence does, comes past the pause
            // that ends the wheel sequence before it (kPrLayoutWheelSequenceGap). The rest of the sequence's wheels,
            // which may come in other sendInputs, one for each of its ticks, go on with it.
            for (InputEvent& input : pending.events) {
                prAppEventSetText(&input.event, input.text);
                input.event.time = prClockNow(&s.clock);
                if (input.event.kind == PrAppEventKind_Scroll) {
                    if (input.gesture && !prClockTimeIsNone(page->lastWheel)) {
                        PrClockTime after = page->lastWheel + kPrLayoutWheelSequenceGap + 1;
                        if (input.event.time < after)
                            input.event.time = after;
                    }
                    page->lastWheel = input.event.time;
                }
                dispatchEvent(s, page, input.event);
            }
            s.engine->resolveInput(page);
            s.engine->checkpoint();
        }
    }
    return any;
}

// Brings each page's presentation up to date at its layout extent (prHtmlPageLayoutExtent), and returns true if that
// started a fetch, which a server is to answer, or whose response the host has already posted. An update computes the
// styles that no update has yet, which start the fetches of the images that they name. A document whose load ended
// before its first rendering update, as an XML document's may, has its images fetched only then. Writes to `started`
// whether a fetch now waits for a server, where none waited before.
bool renderFetches(HostState& s, bool* started) {
    uint64_t posts = postsOf(s);
    bool network = waitsForNetwork(s, false);
    for (const std::unique_ptr<Page>& page : s.pages) {
        PrCssPresentation* presentation = page->htmlPage != nullptr ? prHtmlPagePresentation(page->htmlPage) : nullptr;
        if (presentation != nullptr)
            prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(prHtmlPageLayoutExtent(page->htmlPage)));
    }
    runNetwork(s);
    *started = !network && waitsForNetwork(s, false);
    return *started || postsOf(s) != posts;
}

// Reads the DER certificate of the PEM file at `path`, its first one, into `out`. Returns false if it cannot.
bool readPemCertificate(const std::filesystem::path& path, std::string* out) {
    PrTextBuffer text = {};
    bool ok = harnessReadFile(&text, path.string().c_str());
    std::string pem = ok ? std::string(prTextBufferView(&text).data, prTextBufferView(&text).size) : std::string();
    prTextBufferReset(&text);
    const std::string begin = "-----BEGIN CERTIFICATE-----";
    size_t start = pem.find(begin);
    size_t end = pem.find("-----END CERTIFICATE-----");
    if (start == std::string::npos || end == std::string::npos || end < start)
        return false;
    PrStringView body{pem.data() + start + begin.size(), end - start - begin.size()};
    out->assign(prBase64DecodedCapacity(body.size), '\0');
    size_t size = 0;
    if (!prBase64Decode(body, out->data(), out->size(), &size))
        return false;
    out->resize(size);
    return true;
}

} // namespace

// The page's input, a list of events, each an object with a type (pointerMove, pointerDown, pointerUp, pointerCancel,
// scroll, keyDown, keyUp or text) and the fields of PrAppEvent that the type uses: x, y, button, pointerType (mouse,
// pen or touch), pointerId, primary, pressure, tiltX, tiltY, twist, width, height, deltaX, deltaY, modifiers as
// PrAppModifierFlags, key as a key value of UI Events, code as a code of UI Events, and text. A scroll with `gesture`
// set starts a gesture of its own, as the first wheel of an automation's action sequence does. The host dispatches it
// through the page's view as a task, as a user's input arrives (dispatchInput).
bool HostShell::sendInput(Page* page, PrStringView events, std::string* error) {
    PrJson* json = prJsonCreate();
    bool ok = prJsonParseWtf8(json, events, kPrJsonMaxDepth, nullptr) && prJsonKind(json, 0) == PrJsonKind_Array;
    PendingInput pending;
    for (uint32_t i = 0; ok && i < prJsonCount(json, 0); ++i) {
        InputEvent event;
        ok = readInputEvent(json, prJsonElement(json, 0, i), &event);
        if (ok)
            pending.events.push_back(std::move(event));
        else
            *error = "sendInput: event " + std::to_string(i) + " has no known type";
    }
    prJsonDestroy(json);
    if (ok)
        page->input.push_back(std::move(pending));
    return ok;
}

void HostShell::stopPage(Page* page) {
    page->finished = true;
}

// A page's realm runs the preludes, once its global is its window.
void HostShell::realmOpened(Page* PR_NULLABLE page, PrJsRealm* realm, PrHtmlPage* PR_NULLABLE htmlPage) {
    if (page == nullptr)
        return;
    page->realm = realm;
    page->htmlPage = htmlPage;
    for (const std::string& prelude : state->preludes)
        page->ok = runFile(*state, realm, prelude.c_str()) && page->ok;
}

// Interrupts the pages' scripts once the system's clock passes the run's deadline (PageHost::setTimeout), so that a
// script that never returns to the event loop, or work that scripts start without end, cannot keep the run past it.
bool HostShell::pastDeadline() {
    return !prClockTimeIsNone(state->deadline) && prClockNow(systemClock()) >= state->deadline;
}

bool HostShell::waitForModule(double delay) {
    return page_host::waitForModule(state, delay);
}

PageHost::PageHost(PrTextShaper* shaper, PrMediaCodec* PR_NULLABLE media) : state_(std::make_unique<HostState>()) {
    HostState& s = *state_;
    makeClock(s);
    s.fonts = prFontSetCreate(nullptr);
    // The PDF standard fonts, and the Complete bundle for the characters that they lack.
    const PrFontBundle bundles[] = {PrFontBundle_Standard14, PrFontBundle_Complete};
    prFontBundleInstall(s.fonts, programResources(), bundles, 2);
    PrTextFontDesc defaultFontDesc{.set = s.fonts, .style = prFontStyleDefault()};
    s.font = prTextFontCreate(&defaultFontDesc);
    s.shaper = shaper;
    s.compress = prCompressCodecSetCreateDefault();
    s.images = prImageCodecSetCreateDefault(s.compress);
    s.media = media;
    startRun(s);
}

PageHost::~PageHost() {
    HostState& s = *state_;
    stopRun(s);
    closeNetwork(s);
    prTextFontRelease(s.font);
    prImageCodecSetDestroy(s.images);
    prCompressCodecSetDestroy(s.compress);
    prFontSetDestroy(s.fonts);
}

void PageHost::reset() {
    HostState& s = *state_;
    stopRun(s);
    s.timedOut = false;
    startRun(s);
}

bool PageHost::addCapture(const std::filesystem::path& capture, std::string* pageUrl, const std::filesystem::path& page) {
    return state_->captures.add(capture, pageUrl, page);
}

void PageHost::addPrelude(const std::filesystem::path& script) {
    state_->preludes.push_back(script.string());
}

bool PageHost::addFont(const std::filesystem::path& file) {
    std::string path = file.string();
    const PrFont* font = nullptr;
    BlobRef opened = BlobRef::adopt(prFileOpen(systemFiles(), path));
    if (!opened || prFontCreate(opened, 0, nullptr, &font) != PrStatus_Ok) {
        fprintf(stderr, "cannot load the font %s\n", path.c_str());
        return false;
    }
    PrFontFaceDescriptor descriptor = prFontFaceDescriptorDefault();
    prFontSetAdd(state_->fonts, &descriptor, font);
    prFontRelease(font);
    return true;
}

PrFontSet* PageHost::fonts() {
    return state_->fonts;
}

void PageHost::setHinting(PrFontHinting hinting, PrFontHinter* PR_NULLABLE hinter) {
    prFontSetSetHinting(state_->fonts, hinting, hinter);
}

void PageHost::setRenderer(PrDrawRenderer* PR_NULLABLE renderer, PrDrawRenderer* PR_NULLABLE rasterizer,
        PrTextureCache* PR_NULLABLE rasterizerTextures) {
    state_->renderer = renderer;
    state_->rasterizer = rasterizer;
    state_->rasterizerTextures = rasterizerTextures;
}

void PageHost::setTextures(PrTextureCache* PR_NULLABLE textures) {
    state_->textures = textures;
}

void PageHost::repaint(Page* page) {
    PrCssPresentation* presentation = page->htmlPage != nullptr ? prHtmlPagePresentation(page->htmlPage) : nullptr;
    if (presentation == nullptr)
        return;
    prLayoutTreeRepaint(prCssPresentationTree(presentation));
}

void PageHost::setPageGap(float gap) {
    state_->pageGap = gap;
}

void PageHost::useVirtualTime() {
    HostState& s = *state_;
    s.now = &s.virtualTime;
    // A deadline that started before holds on the virtual clock from here, for what is left of it.
    if (!prClockTimeIsNone(s.deadline)) {
        double left = std::max(s.deadline - prClockNow(systemClock()), 0.0);
        s.virtualDeadline = s.virtualTime + left + kVirtualDeadlineMargin;
    }
}

const PrClock* PageHost::clock() const {
    return &state_->clock;
}

void PageHost::setMixer(PrAudioMixer* PR_NULLABLE mixer) {
    state_->mixer = mixer;
}

bool PageHost::setServerControl(uint16_t port) {
    HostState& s = *state_;
    s.controlPort = port;
    return s.control.connect(port);
}

void PageHost::settleNetwork() {
    HostState& s = *state_;
    if (!s.virtualNetwork || !s.control.connected())
        return;
    // The loop runs the timers that are due after each turn's tasks, so a turn after the one that saw the clock's last
    // move runs after them.
    prNetPostBlocking(s.net, [](void* PR_NULLABLE) {}, nullptr);
    prNetPostBlocking(s.net, [](void* PR_NULLABLE) {}, nullptr);
    s.control.settleTime(s.socketsClock.elapsed.load(), kIdleTimeout);
}

void PageHost::paceAudio(PrAudioOutput* output) {
    state_->pacedAudio = output;
    prAudioMemoryAdvance(output, virtualTimeOf(*state_));
}

void PageHost::runAllAnimationFrames() {
    state_->allFrames = true;
}

bool PageHost::useNetwork() {
    if (state_->net != nullptr) {
        fprintf(stderr, "the network is chosen before any page loads\n");
        return false;
    }
    if (!prBackendIsBuilt(prNetSelectInterface(), PrNetBackend_Default) ||
            !prBackendIsBuilt(prTlsSelectInterface(), PrTlsBackend_Default)) {
        fprintf(stderr, "this build has no network\n");
        return false;
    }
    state_->sockets = true;
    return true;
}

bool PageHost::useDiskCache(const std::filesystem::path& directory) {
    if (!useNetwork())
        return false;
    state_->cacheDirectory = directory.string();
    return true;
}

void PageHost::addHostRule(const std::string& host, const std::string& target) {
    state_->hostRules.emplace_back(host, target);
}

bool PageHost::addTrustAnchor(const std::filesystem::path& pem) {
    std::string anchor;
    if (!readPemCertificate(pem, &anchor)) {
        fprintf(stderr, "cannot read the certificate %s\n", pem.string().c_str());
        return false;
    }
    state_->anchors.push_back(std::move(anchor));
    return true;
}

bool PageHost::setCaptureWait(const std::filesystem::path& script) {
    PrTextBuffer text = {};
    bool ok = harnessReadFile(&text, script.string().c_str());
    if (ok)
        state_->captureWait.assign(prTextBufferView(&text).data, prTextBufferView(&text).size);
    else
        fprintf(stderr, "cannot read %s\n", script.string().c_str());
    prTextBufferReset(&text);
    return ok;
}

const std::string& PageHost::captureWaitSource() const {
    return state_->captureWait;
}

void PageHost::setCaptureWaitSource(const std::string& source) {
    state_->captureWait = source;
}

bool PageHost::runFile(const char* path) {
    return page_host::runFile(*state_, nullptr, path) && state_->engine->checkpoint();
}

bool PageHost::pastDeadline() const {
    return !prClockTimeIsNone(state_->deadline) && prClockNow(systemClock()) >= state_->deadline;
}

void PageHost::collectAlways() {
    HostState& s = *state_;
    s.collectAlways = true;
    if (s.engine != nullptr)
        s.engine->collectAlways();
}

Page* PR_NULLABLE PageHost::load(const std::string& location, Capture capture, const std::string& contentLanguage) {
    HostState& s = *state_;
    std::string url = location;
    if (!isUrl(location)) {
        std::error_code error;
        if (!std::filesystem::is_regular_file(location, error)) {
            fprintf(stderr, "cannot read %s\n", location.c_str());
            return nullptr;
        }
        url = urlOfPath(location);
        // A file with a Content-Language is served from the captures, which answer with the header, and one without is
        // fetched as any file is.
        if (!contentLanguage.empty())
            s.captures.add(url, location, Captures::contentTypeOf(location), contentLanguage);
        else
            s.captures.remove(url);
    } else if (!contentLanguage.empty()) {
        fprintf(stderr, "%s: --content-language serves a page from its file, not from a URL\n", location.c_str());
        return nullptr;
    }
    PrHtmlHost host = startPage(s, location, url);
    Page& run = *static_cast<Page*>(host.context);
    PrHtmlHost scripted = s.engine->host(host, s.scripts);
    PrHtmlPage* htmlPage = prHtmlPageCreate(&scripted);
    prHtmlPageSetUserPreferences(htmlPage, &s.preferences);
    prHtmlPageSetViewport(htmlPage, run.viewport);
    run.requested = true;
    run.capture = capture;
    if (!run.ok)
        return &run;
    PrStatus navigated = prHtmlPageNavigate(htmlPage, url);
    if (navigated != PrStatus_Ok) {
        PrStringView name = prStatusName(navigated);
        fprintf(stderr, "%s: cannot load %s: %.*s\n", run.name.c_str(), url.c_str(), int(name.size), name.data);
        run.ok = false;
    }
    run.ok = s.engine->checkpoint() && run.ok;
    return &run;
}

void PageHost::disableScripts() {
    state_->scripts = false;
}

void PageHost::setUserPreferences(const PrAppUserPreferences& preferences) {
    state_->preferences = preferences;
}

PrAppUserPreferences PageHost::userPreferences() const {
    return state_->preferences;
}

void PageHost::setViewport(PrVec2 viewport) {
    state_->viewport = viewport;
}

void PageHost::setWorkers(PrTaskPool* PR_NULLABLE workers) {
    HostState& s = *state_;
    s.workers = workers;
    stopRun(s);
    startRun(s);
}

void PageHost::setRestyleThreads(uint32_t threads) {
    HostState& s = *state_;
    s.restyleThreads = threads;
    stopRun(s);
    startRun(s);
}

void PageHost::verifyRendering() {
    state_->verify = true;
}

uint32_t PageHost::verify(PrVec2 viewport) {
    uint32_t failed = 0;
    for (const std::unique_ptr<Page>& page : state_->pages) {
        if (state_->verify && page->htmlPage != nullptr) {
            if (PrCssPresentation* presentation = prHtmlPagePresentation(page->htmlPage)) {
                // Painting brings the presentation up to date, as a frame does.
                PrLayoutPlayer* player = prLayoutPlayerCreate();
                PrDrawPlay play{};
                paint(page.get(), Media_Screen, viewport, prAppDisplayDefault(), state_->preferences,
                    prAffine2Identity(), player, &play);
                prLayoutPlayerDestroy(player);
                verifyRender(page.get(), presentation);
            }
        }
        failed += page->verifyFailed ? 1 : 0;
    }
    return failed;
}

bool PageHost::pageOk(const Page* page) {
    return page->ok;
}

const std::string& PageHost::pageName(const Page* page) {
    return page->name;
}

PrHtmlPage* PR_NULLABLE PageHost::htmlPage(const Page* page) {
    return page->htmlPage;
}

void PageHost::setTimeout(double timeout) {
    HostState& s = *state_;
    s.deadline = timeout >= 0 ? prClockNow(systemClock()) + timeout : prClockTimeNone();
    s.virtualDeadline = timeout >= 0 && s.now != nullptr ? *s.now + timeout + kVirtualDeadlineMargin : -1;
    s.sleepBudget = timeout;
}

RunEnd PageHost::run(double timeout) {
    HostState& s = *state_;
    if (timeout >= 0)
        setTimeout(timeout);
    const PrClockTime deadline = s.deadline;
    const double virtualDeadline = s.virtualDeadline;
    for (;;) {
        // Each turn runs one task, one rendering update or one wait, so the reads of the clock count from here.
        resetClockReads(s);
        destroyClosed(s);
        // The deadline on the system's clock ends a run at a point that depends on how fast the machine is, so the run
        // says so (timing). The virtual clock's deadline does not.
        if (!prClockTimeIsNone(deadline) && prClockNow(systemClock()) >= deadline) {
            reportDeadline(s);
            return RunEnd_TimedOut;
        }
        // A job that the deadline interrupted ends the run as the deadline does.
        if (!s.engine->checkpoint()) {
            if (prClockTimeIsNone(deadline) || prClockNow(systemClock()) < deadline)
                return RunEnd_Failed;
            reportDeadline(s);
            return RunEnd_TimedOut;
        }
        runNetwork(s);
        // Pages that fetch again and again while the clock stands for each fetch make no progress on the virtual clock,
        // as a script that polls a server for what never comes does, and end as its deadline would end them. A frame's
        // page that goes takes the count of its fetches with it, so the count can fall.
        uint64_t fetched = fetchesStarted(s);
        s.fetchesAtMove = std::min(s.fetchesAtMove, fetched);
        if (s.now != nullptr && fetched - s.fetchesAtMove > kStallFetches) {
            fprintf(stderr, "the pages started %llu fetches while the virtual clock stood\n",
                (unsigned long long)(fetched - s.fetchesAtMove));
            return RunEnd_TimedOut;
        }
        // A run stops once each page that it loaded is done, whatever an iframe or a page's own work waits for.
        bool requested = false;
        bool finished = true;
        for (const std::unique_ptr<Page>& page : s.pages) {
            requested |= page->requested;
            finished &= !page->requested || page->finished;
        }
        bool done = requested && finished;
        // The pages' own work moves the clock too, as each document that replaces another does, and pages that move it
        // past the deadline end as a wait past it would end them.
        if (!done && virtualDeadline >= 0 && *s.now > virtualDeadline)
            return RunEnd_TimedOut;
        // A page's input comes first, as a user's input does when a page waits for it.
        if (!done && dispatchInput(s))
            continue;
        // The pages, and the frames in them, run on the single agent's event loop. While a server answers a fetch, the
        // clock stands, unless every page is done and the fetch is not one that a rendering update started.
        double delay = prDomAgentNextTaskDelay(s.agent);
        bool network = waitsForNetwork(s, true);
        if (!network) {
            s.awaitingRender = false;
            s.controlPoll = kControlPollFirst;
        }
        if (delay != 0 && network && (!done || s.awaitingRender)) {
            // A server whose requests each sleep on purpose, or send nothing more, moves the clock, up to the next
            // timer or the end of the first sleep, whichever is sooner, as the time would pass in a browser. How long
            // the server takes to answer otherwise moves nothing, so what the pages do depends on what the server does
            // and not on load. Pages that wait for nothing but what the server sends no more of end as a deadline ends
            // them.
            double end = -1;
            if (s.now != nullptr && s.control.connected() && serverSleeps(s, &end)) {
                // A server writes what comes before a sleep, and then sleeps, so what it wrote reaches the pages before
                // the clock moves for the sleep.
                if (networkDelivers(s))
                    continue;
                double step = std::max(delay > 0 ? std::min(delay, end - *s.now) : end - *s.now, 0.0);
                if (std::isinf(step) || (virtualDeadline >= 0 && *s.now + step > virtualDeadline))
                    return RunEnd_TimedOut;
                if (s.sleepBudget >= 0) {
                    if (step > s.sleepBudget) {
                        fprintf(stderr, "the pages waited on the server's sleeps for longer than their timeout\n");
                        return RunEnd_TimedOut;
                    }
                    s.sleepBudget -= step;
                }
                moveClock(s, step);
                if (wakeSleeps(s, false) || step > 0) {
                    s.controlPoll = kControlPollFirst;
                    continue;
                }
            }
            // Nothing posts to the agent when a fetch that no page waits for ends, so the host looks again as it does
            // for the server's control.
            PrClockTime poll = prClockTimeNone();
            if (s.control.connected() || !fetching(s)) {
                poll = prClockNow(systemClock()) + s.controlPoll;
                s.controlPoll = std::min(s.controlPoll * 2, kControlPollLast);
            }
            waitForWake(s, prClockTimeEarliest(poll, deadline));
            continue;
        }
        // Pages in which only animations want frames have nothing left to run, once their presentations fetch nothing
        // more.
        if (done || prDomAgentIsIdle(s.agent) || delay < 0) {
            bool started = false;
            if (!renderFetches(s, &started))
                return RunEnd_Done;
            s.awaitingRender = started;
            continue;
        }
        if (delay > 0) {
            // A browser has a rendering opportunity before a wait ends, so the presentations come up to date before the
            // clock moves, and the fetches that the update starts are answered while it stands.
            bool started = false;
            if (renderFetches(s, &started)) {
                s.awaitingRender = started;
                continue;
            }
            if (virtualDeadline >= 0 && *s.now + delay > virtualDeadline)
                return RunEnd_TimedOut;
            if (!waitMilliseconds(s, delay))
                return RunEnd_Failed;
        }
        if (s.now != nullptr && ++s.standingTasks > kBusyTasks)
            advanceClock(s, kBusyTask);
        prDomAgentRun(s.agent, 0);
    }
}

void PageHost::stopWaiting() {
    state_->timedOut = true;
}

void PageHost::input(Page* page, const PrAppEvent& event) {
    dispatchEvent(*state_, page, event);
}

void PageHost::setInteractive(Page* page, PrAppWindow* window) {
    if (page->htmlPage == nullptr)
        return;
    prHtmlViewSetWindow(viewOf(page), window);
    prHtmlViewSetCaretHidden(viewOf(page), false);
}

bool PageHost::stopped(const Page* page) {
    return page->finished;
}

bool PageHost::finished(const Page* page) {
    if (page->htmlPage == nullptr)
        return true;
    PrDomElement* root = prDomDocumentElement(prHtmlWindowDocument(prHtmlPageWindow(page->htmlPage)));
    if (root == nullptr)
        return true;
    PrDomTokenList* classes = prDomTokenListCreate(root, "class", nullptr);
    bool waiting = prDomTokenListContains(classes, "reftest-wait");
    prDomTokenListDestroy(classes);
    return !waiting;
}

PrHtmlView* PR_NULLABLE PageHost::prepareScreen(Page* page, PrVec2 viewport, const PrAppDisplay& display,
        const PrAppUserPreferences& preferences) {
    if (page->htmlPage == nullptr || prHtmlPagePresentation(page->htmlPage) == nullptr)
        return nullptr;
    PrHtmlView* view = viewOf(page);
    if (page->paged) {
        prHtmlViewSetPaged(view, nullptr, 0);
        page->paged = false;
    }
    page->viewport = viewport;
    prHtmlViewSetViewport(view, viewport);
    prHtmlViewSetDisplay(view, &display);
    prHtmlViewSetUserPreferences(view, &preferences);
    prepareWithFetches(view, prHtmlViewPrepare);
    return view;
}

PrHtmlView* PR_NULLABLE PageHost::preparePrint(Page* page, const PrLayoutPageBox& initial, const PrAppDisplay& display,
        const PrAppUserPreferences& preferences) {
    if (page->htmlPage == nullptr || prHtmlPagePresentation(page->htmlPage) == nullptr)
        return nullptr;
    PrHtmlView* view = viewOf(page);
    prHtmlViewSetDisplay(view, &display);
    prHtmlViewSetUserPreferences(view, &preferences);
    // Paginating again lays the whole document out again, so a view that stays paged in the same box is left as it is.
    float gap = state_->pageGap;
    if (!page->paged || !prMemEquals(&page->pageBox, &initial, sizeof(PrLayoutPageBox)) || page->pageGap != gap)
        prHtmlViewSetPaged(view, &initial, gap);
    page->paged = true;
    page->pageBox = initial;
    page->pageGap = gap;
    prepareWithFetches(view, [](PrHtmlView* paged) { prHtmlViewPageCount(paged); });
    return view;
}

bool PageHost::paint(Page* page, Media media, PrVec2 viewport, const PrAppDisplay& display,
        const PrAppUserPreferences& preferences, PrAffine2 transform, PrLayoutPlayer* player, PrDrawPlay* out) {
    // A paint for print media shows the pages on US letter paper down the viewport.
    if (media == Media_Print && page->htmlPage != nullptr) {
        page->viewport = viewport;
        prHtmlViewSetViewport(viewOf(page), viewport);
    }
    PrHtmlView* view = nullptr;
    if (media == Media_Print)
        view = preparePrint(page, prLayoutPageBoxDefault(), display, preferences);
    else
        view = prepareScreen(page, viewport, display, preferences);
    if (view == nullptr)
        return false;
    prHtmlViewFlush(view);
    prLayoutCompositorPlay(page->compositor, 0, transform, player, out);
    if (state_->verify && media == Media_Print)
        verifyPrint(page, prHtmlPagePresentation(page->htmlPage));
    else if (state_->verify)
        verifyRender(page, prHtmlPagePresentation(page->htmlPage));
    return true;
}

bool PageHost::scroll(Page* page, PrVec2 delta, const PrVec2* PR_NULLABLE at, bool continues) {
    PR_ASSERT(page->compositor != nullptr);
    PrLayoutVec by = prLayoutVecFromPx(delta);
    if (at == nullptr) {
        PrLayoutVec moved = prLayoutCompositorScroll(page->compositor, 0, kPrLayoutNodeNone, by);
        return moved.x.raw != 0 || moved.y.raw != 0;
    }
    return prLayoutCompositorScrollAt(page->compositor, 0, prLayoutVecFromPx(*at), by,
        continues ? PrLayoutWheelPhase_Continue : PrLayoutWheelPhase_Begin, false, prClockNow(clock()));
}

void PageHost::play(Page* page, PrAffine2 transform, PrLayoutPlayer* player, PrDrawPlay* out) {
    PR_ASSERT(page->compositor != nullptr);
    prLayoutCompositorPlay(page->compositor, 0, transform, player, out);
}

bool PageHost::print(Page* page, const PrLayoutPageBox& initial, const PrAppDisplay& display,
        const PrAppUserPreferences& preferences, std::vector<PrintedPage>& pages) {
    PrHtmlView* view = preparePrint(page, initial, display, preferences);
    if (view == nullptr)
        return false;
    uint32_t count = prHtmlViewPageCount(view);
    PrLayoutPlayer* player = prLayoutPlayerCreate();
    for (uint32_t i = 0; i < count; ++i) {
        PrDrawPlay play = prHtmlViewPaintPage(view, i, player);
        prDrawPictureRetain(play.picture);
        PrLayoutPage printed = prHtmlViewPage(view, i);
        PrLayoutPageSheet sheet = prLayoutPageBoxSheet(&printed.box);
        pages.push_back(PrintedPage{
            .picture = play.picture,
            .extent = prLayoutVecToPx(sheet.extent),
            .bleed = prLayoutRectToPx(sheet.bleed),
            .trim = prLayoutRectToPx(sheet.trim),
        });
    }
    prLayoutPlayerDestroy(player);
    if (state_->verify)
        verifyPrint(page, prHtmlPagePresentation(page->htmlPage));
    return true;
}

bool PageHost::writeDocument(Page* page, Media media, const PrLayoutPageBox& pageBox, PrVec2 viewport,
        PrDrawWriterBackend backend, bool archival, const std::filesystem::path& path, DocumentTimings* PR_NULLABLE timings) {
    const PrClock* clock = systemClock();
    PrClockTime started = prClockNow(clock);
    PrHtmlView* view = nullptr;
    if (media == Media_Print)
        view = preparePrint(page, pageBox, prAppDisplayDefault(), userPreferences());
    else
        view = prepareScreen(page, viewport, prAppDisplayDefault(), userPreferences());
    PrClockTime prepared = prClockNow(clock);
    PrDrawWriterOptions options = prDrawWriterOptionsDefault();
    options.compress = state_->compress;
    options.images = state_->images;
    // The writer rasterizes what its format cannot express with the renderer that presents the pages, which renders in
    // memory, and reads the pages' textures in place on its device.
    options.rasterizer = state_->renderer;
    options.tasks = state_->workers;
    options.archival = archival;
    PrDrawWriter* writer = nullptr;
    std::vector<std::string> outputs;
    uint64_t scopes = prPerfCursor();
    bool ok = view != nullptr && prDrawWriterCreateBackend(backend, &options, &writer) == PrStatus_Ok;
    ok = ok && prHtmlViewWriteDocument(view, writer, [](void* PR_NULLABLE context, uint32_t output, PrByteView data) {
        std::vector<std::string>& written = *static_cast<std::vector<std::string>*>(context);
        if (output >= written.size())
            written.resize(output + 1);
        written[output].append(reinterpret_cast<const char*>(data.data), data.size);
    }, &outputs);
    prDrawWriterDestroy(writer);
    if (!ok) {
        fprintf(stderr, "%s: no rendering to write\n", pageName(page).c_str());
        return false;
    }
    if (state_->verify && media == Media_Print)
        verifyPrint(page, prHtmlPagePresentation(page->htmlPage));
    PrClockTime filing = prClockNow(clock);
    // The files of an earlier write go first, so that what remains is this write's.
    std::error_code error;
    for (const std::filesystem::path& file : documentFiles(path))
        std::filesystem::remove(file, error);
    size_t bytes = 0;
    for (size_t i = 0; i < outputs.size() && ok; ++i) {
        std::filesystem::path file = outputs.size() > 1 ? documentPageFile(path, uint32_t(i + 1)) : path;
        ok = prFileWrite(systemFiles(), file.string(), prStringBytes(outputs[i]));
        bytes += outputs[i].size();
    }
    if (timings != nullptr) {
        *timings = DocumentTimings{
            .pages = media == Media_Print ? prHtmlViewPageCount(view) : 1,
            .bytes = bytes,
            .layout = prepared - started,
            .file = prClockNow(clock) - filing,
        };
        // The view's phases are its profiling's scopes.
        prPerfRead(&scopes, [](const PrPerfScope* scope, void* PR_NULLABLE context) {
            DocumentTimings& phases = *static_cast<DocumentTimings*>(context);
            double took = prPerfMilliseconds(scope->end - scope->begin);
            PrStringView name = scope->site->name;
            if (name == "html.view.paint")
                phases.paint += took;
            else if (name == "html.view.semantics")
                phases.semantics += took;
            else if (name == "html.view.write")
                phases.write += took;
        }, timings);
    }
    if (!ok)
        fprintf(stderr, "%s: cannot write %s\n", pageName(page).c_str(), path.string().c_str());
    return ok;
}

void PageHost::prepareWithFetches(PrHtmlView* view, void (*prepare)(PrHtmlView* view)) {
    prepare(view);
    // Preparing a document that computes a style for the first time starts the fetches of the images that the style
    // names. The responses are used in tasks, which run before the document is prepared again with them. A page whose
    // styles were computed before its load ended had its load wait for them instead.
    HostState& s = *state_;
    PrClockTime deadline = prClockNow(systemClock()) + (s.timedOut ? 0 : kPaintNetworkWait);
    for (uint32_t pass = 0; pass < kMaxPaintPasses; ++pass) {
        // Every response that the server is to send arrives before the document is prepared again.
        bool ran = false;
        for (;;) {
            runNetwork(s);
            while (prDomAgentNextTaskDelay(s.agent) == 0 && prDomAgentRun(s.agent, 0))
                ran = true;
            if (!waitsForNetwork(s, false))
                break;
            wakeServerSleeps(s);
            PrClockTime poll = s.control.connected() ? prClockNow(systemClock()) + kControlPollLast : deadline;
            if (!waitForWake(s, prClockTimeEarliest(poll, deadline)) && prClockNow(systemClock()) >= deadline)
                break;
        }
        if (!ran)
            break;
        prepare(view);
    }
}

PrTaskPool* PR_NULLABLE PageHost::workers() const {
    return state_->workers;
}

std::string PageHost::pageTitle(Page* page) {
    if (page->htmlPage == nullptr)
        return {};
    PrRawString title = prDomDocumentTitle(prHtmlWindowDocument(prHtmlPageWindow(page->htmlPage)));
    PrStringView view = prRawStringView(&title);
    std::string result(view.data != nullptr ? view.data : "", view.size);
    prRawStringReset(&title);
    return result;
}

} // namespace page_host
