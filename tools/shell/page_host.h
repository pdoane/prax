// A host for HTML pages: loads them through lib/html's host callbacks, runs their scripts with the engine's JavaScript
// APIs, and paints their rendering.
//
// A host runs its pages either until a time (advance), as a viewer that shows them does, or until they end the run
// (run). A page ends the run by calling stopRun() once it is done. A page that is loaded to be captured is done once it
// is ready to be captured, which a script that waits on the page's own events decides (Capture_Wait), so that a capture
// never depends on how long the page's timers or animations would keep it busy.
//
// A page loads by URL: its page navigates to it through the host's fetcher, as a browser loads a document. A path loads
// at its file: URL. Unless the host uses sockets (useNetwork), the pages' network runs on the host's thread before each
// task, so that every run answers its fetches in the same order. A page that does not load is written to stderr. Each
// page runs its scripts in its own context, and an iframe's page in another context, all on one event loop. Pages
// render in the checkout's fonts, which are metric-compatible with the faces that pages expect for the generic
// families, and in the fonts added to the host, which act as fonts installed on the system. Text is shaped by the
// shaper that the host is created with.
//
// A host and its pages are used from one thread at a time.

#pragma once

#include "pr/app.h"
#include "pr/app_display.h"
#include "pr/app_user_preferences.h"
#include "pr/audio_mixer.h"
#include "pr/draw_renderer.h"
#include "pr/draw_writer_select.h"
#include "pr/font.h"
#include "pr/layout_page.h"
#include "pr/media.h"
#include "pr/semantic.h"
#include "pr/task.h"
#include "pr/texture_cache.h"
#include "pr/vec.h"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

struct PrGpuDevice;
struct PrHtmlPage;
struct PrHtmlView;
struct PrTextShaper;

PR_ASSUME_NONNULL_BEGIN

namespace page_host {

// A page that a host loaded. It lives as long as its host.
struct Page;

// The state of a host: its script runtime, event loop, network, fonts and pages.
struct HostState;

// Whether a page is loaded to be captured, as a reftest or its reference.
enum {
    Capture_None,
    Capture_Wait,       // the page runs the capture's wait once it has loaded (setCaptureWait), which stops the run
};
typedef uint8_t Capture;

// How a host's run ended (PageHost::run).
enum {
    RunEnd_Done,        // every page that load loaded stopped the run, or nothing was left that could run
    RunEnd_TimedOut,    // the timeout passed first
    RunEnd_Failed,      // a job failed outside any page
};
typedef uint8_t RunEnd;

// The media type that a page renders for (mediaqueries-4/#media-types).
enum {
    Media_Screen,   // as it renders in the viewport (PageHost::paint)
    Media_Print,    // printed, in the pages of its page boxes (PageHost::print)
};
typedef uint8_t Media;

// A host of pages, as this header describes.
class PageHost {
public:
    // Creates a host whose pages' text is shaped by `shaper`, and whose media resources `media` reads, or none plays if
    // it is null. Each must outlive the host.
    PageHost(PrTextShaper* shaper, PrMediaCodec* PR_NULLABLE media);
    ~PageHost();
    PageHost(const PageHost&) = delete;
    PageHost& operator=(const PageHost&) = delete;

    // Closes every page, and gives the pages loaded afterward a new script runtime, event loop and clock, as a new host
    // would. Everything that serves and renders them (the settings below, the network, fonts, layout and codecs) is
    // kept, which is the saving that a run of many pages in one host makes.
    void reset();

    // Serves the resources that a captured page loads, as tools/pages/pages.py saves them. `capture` is a JSON file
    // that holds the page's URL ("url") and the Content-Type it was served with ("type"), each resource that was
    // captured ("resources": an array of {"url", "file", "type"}, each file relative to the JSON's directory), and each
    // that was left out ("omitted": an array of {"url", "reason"}). A request for a captured URL is answered from its
    // file with its type, whatever its host, and the page loads at its URL with its type. A request for an omitted URL
    // is a network error, so that a capture never reaches the network. A captured response is the local copy of what
    // the page loads, so it is answered as a local one is: as from the request's own origin
    // (PrFetchResponseType_Basic), with no CORS check. The page's URL is answered from `page`, or from the HTML file
    // beside the JSON if `page` is empty. Writes the page's URL to `pageUrl`. Returns false, saying why on stderr, if
    // the file cannot be read.
    bool addCapture(const std::filesystem::path& capture, std::string* pageUrl, const std::filesystem::path& page = {});

    // Runs `script` in each window that the pages loaded afterward open, before its document's own scripts.
    void addPrelude(const std::filesystem::path& script);

    // Adds the font of the file `file` to the host's set. Returns false, saying why on stderr, if the file does not
    // load.
    bool addFont(const std::filesystem::path& file);

    // Returns the host's font set, which the pages set their text in, to add faces and families to. The host owns it.
    PrFontSet* fonts();

    // Hints the fonts of the pages loaded afterward, the host's and their own, by `hinter` in the mode `hinting`, or
    // draws them as designed with a null hinter, as the host does until this is called (prFontSetSetHinting). The
    // hinter must outlive the host.
    void setHinting(PrFontHinting hinting, PrFontHinter* PR_NULLABLE hinter);

    // Sets the renderer that presents the pages loaded after the call, which rasterizes what a writer's format cannot
    // express, and which the pages draw into their own content with, such as canvas bitmaps (PrHtmlHost::renderer).
    // That content lives on the renderer's device. A renderer on a GPU has `rasterizer`, a renderer in memory, which
    // draws the content that the pages read back, with its images realized in `rasterizerTextures`
    // (PrHtmlHost::rasterizer). Until this is called, the renderers are null and pages have no such content. The
    // renderers must outlive the pages.
    void setRenderer(PrDrawRenderer* PR_NULLABLE renderer, PrDrawRenderer* PR_NULLABLE rasterizer = nullptr,
        PrTextureCache* PR_NULLABLE rasterizerTextures = nullptr);

    // Sets the cache that realizes the images of the pages loaded afterward. `textures` is a cache on the device that
    // presents the pages, and it must outlive the pages (PrHtmlHost::textures). Without a cache, images draw nothing.
    void setTextures(PrTextureCache* PR_NULLABLE textures);

    // Has the page's next paint record every box again, as the arrival of an image that the page waited for does
    // (prLayoutTreeRepaint).
    void repaint(Page* page);

    // Sets the gap between printed pages, in CSS pixels, as a paint for print media stacks them down the viewport
    // (prHtmlViewSetPaged). The gap is zero until this is called.
    void setPageGap(float gap);

    // Loads the pages afterward without running their scripts, as a browser with scripting disabled does. Scripts that
    // the host runs (runFile) still run.
    void disableScripts();

    // Loads the pages afterward for a user with `preferences`, or returns the preferences that they load with. They
    // load with neutral preferences until this is called.
    void setUserPreferences(const PrAppUserPreferences& preferences);
    PrAppUserPreferences userPreferences() const;

    // Loads the pages afterward in a viewport of `viewport` CSS pixels, so that their scripts measure the layout that a
    // paint at that viewport renders. They load in WPT's 800x600 until this is called.
    void setViewport(PrVec2 viewport);

    // Shares the threads of `workers`, which outlives the host, with the work of its pages, such as restyles, and with
    // the documents that it writes; or none. The host's owner may share them too, as a renderer that draws the pages
    // does. Call it before any page loads.
    void setWorkers(PrTaskPool* PR_NULLABLE workers);

    // Restyles on `threads` threads, including the event loop's own thread, as PrDomAgentOptions::restyleThreads
    // describes: 0 means as many as the workers have. Call it before any page loads.
    void setRestyleThreads(uint32_t threads);

    // Runs the pages on a virtual clock, in milliseconds, which starts at the same time in every run and advances only
    // when the pages wait. A wait for a timer or a frame takes no time, and the animation frames that nothing observes
    // are skipped (PrHtmlAnimationFrames_Observed). Without this call, pages run on the system's clock. The clock
    // stands while a fetch waits for the network, unless a server's control says that the request waits on purpose
    // (setServerControl).
    void useVirtualTime();

    // Returns the pages' clock, which the host's agent, fetchers and compositors read too: the virtual clock
    // (useVirtualTime), which is a clock of its own in each run, or else the system's. An audio output that the host
    // paces (paceAudio) runs on it.
    const PrClock* clock() const;

    // Plays the audio of the pages' media elements on `mixer`, which must outlive the host, or without sound if it is
    // null. Call it before any page loads.
    void setMixer(PrAudioMixer* PR_NULLABLE mixer);

    // Asks the control of a server on the loopback, at `port`, what the requests of the pages' connections to it do, so
    // that the virtual clock (useVirtualTime) moves while each request that the pages wait for sleeps on purpose, by as
    // long as the sleep asks, and wakes a sleep once the clock reaches its end. What the pages do then depends on the
    // server's sleeps and not on how long the server takes (tools/suite/wpt/wpt_serve.py, Control). On a virtual clock,
    // the network tells the control where its clock stands as it moves. Returns false if the platform cannot find the
    // pages' connections.
    bool setServerControl(uint16_t port);

    // Says to the server's control (setServerControl) where the clock of the network stands, which on a virtual clock
    // is the virtual time that the runs have moved through, and returns once the control has judged the server's
    // connections by it: whether the network left one idle for longer than it keeps one (wpt_serve.py, Control). A run
    // calls it before it answers, so that what the control finds is found with the run that it follows.
    void settleNetwork();

    // Renders `output`, a memory output that its host paces (PrAudioMemoryPace_Host), in step with the virtual clock:
    // each time the clock moves, the output renders the frames up to it, on the host's thread. So what the pages play
    // on it depends only on the virtual clock. The output must outlive the host.
    void paceAudio(PrAudioOutput* output);

    // Has painting wait for no more responses, for a run that has passed its timeout and answers with what it reached.
    void stopWaiting();

    // Runs every animation frame that an animation wants (PrHtmlAnimationFrames_All), on a virtual clock too, for a
    // host that shows the pages' animations. The pages loaded afterward run this way.
    void runAllAnimationFrames();

    // Checks each page's presentation after every rendering update, and once more when verify() is called, against a
    // full recomputation (prCssPresentationVerify). Writes each page's first failure to stderr as "<page>: presentation
    // verify: <what differs>". Checks the layout of each print's pages too (prLayoutTreeVerify), and writes its failure
    // as "<page>: print verify: <what differs>". The pages loaded afterward are checked.
    void verifyRendering();

    // Brings each page's presentation up to date in a viewport of `viewport` CSS pixels and checks it, as
    // verifyRendering does after a rendering update. Returns the number of pages whose presentation has failed a check
    // so far.
    uint32_t verify(PrVec2 viewport);

    // Fetches over sockets, as a browser does, rather than on the host's thread. Call it before any page loads. Returns
    // false, saying why on stderr, if the build has no network or a page has loaded.
    bool useNetwork();

    // Fetches over sockets with an HTTP cache on disk in `directory`, which outlives the process, as a browser's does.
    // Call it before any page loads. Returns false, saying why on stderr, if the network cannot be used.
    bool useDiskCache(const std::filesystem::path& directory);

    // Resolves `host` to `target` over sockets, as a hosts file does. A host of the form `*.name` covers every
    // subdomain of the name (PrHttpHostRule). Call it before any page loads.
    void addHostRule(const std::string& host, const std::string& target);

    // Trusts the certificate in the PEM file `pem` over HTTPS, as well as the system's. Call it before any page loads.
    // Returns false, saying why on stderr, if the file holds no certificate.
    bool addTrustAnchor(const std::filesystem::path& pem);

    // Runs the script file `script` in each page loaded with Capture_Wait once it has loaded, as the body of a function
    // called on the window with the page's URL and the function that stops the run (stopRun()). The script stops the
    // run once the page is ready to be captured. Returns false, saying why on stderr, if the file cannot be read.
    //
    // Until this is called, the wait is WPT's reftest protocol, as wptrunner's test-wait.js runs it: once the
    // document's fonts are ready, the page has two animation frames to render, and then it is ready unless its root
    // element has the class `reftest-wait`. A page that has the class is sent TestRendered at its root, the event that
    // tells it that it has rendered, and is ready two frames after the class goes.
    bool setCaptureWait(const std::filesystem::path& script);

    // The source of the capture's wait (setCaptureWait), which a host that serves runs restores for each run.
    const std::string& captureWaitSource() const;
    void setCaptureWaitSource(const std::string& source);

    // Runs the script file in the engine's realm outside any page, and the jobs that it queues. Returns false, saying
    // why on stderr, if the file cannot be read or the script throws. Every realm has the shell's functions
    // (script_engine.h), and sendInput sends a page input through the view that presents it.
    bool runFile(const char* path);

    // Returns true if the run's deadline (setTimeout) has passed on the system's clock, as a script that it interrupted
    // finds.
    bool pastDeadline() const;

    // Makes the engine collect at every safepoint, from here and in every engine that the host starts after
    // (ScriptEngine::collectAlways).
    void collectAlways();

    // Starts loading the page at `location`, an absolute URL or a path, which loads at its file: URL. The page loads as
    // the host runs its tasks (run, advance). A page from a path is served with `contentLanguage` as its
    // Content-Language, unless it is empty, as a site's configuration gives the language of what it serves. Returns
    // null, saying why on stderr, if a path names no file, or if a page at a URL is given a Content-Language. A page
    // that fails to load is returned, and pageOk reports the failure once it arrives.
    Page* PR_NULLABLE load(const std::string& location, Capture capture = Capture_None,
        const std::string& contentLanguage = {});

    // Returns true if the page has loaded and run without an error so far.
    static bool pageOk(const Page* page);

    // Returns what the page was loaded from, its path or its URL as load was given it, which names the page in what the
    // host writes to stderr.
    static const std::string& pageName(const Page* page);

    // Returns the browsing context that the page runs in, or null once it is destroyed.
    static PrHtmlPage* PR_NULLABLE htmlPage(const Page* page);

    // Runs the pages until every page that load loaded has stopped the run (stopRun()), or until nothing is left that
    // could run: no job, task or timer, no animation event ahead, and no fetch that a rendering update would start. A
    // page loaded with Capture_Wait stops the run once it is ready to be captured, and one that never becomes ready
    // ends the run once nothing could make it so. With a `timeout` of zero or more, it starts the run's deadline
    // (setTimeout) first; otherwise the deadline that setTimeout started holds, if any.
    RunEnd run(double timeout = -1);

    // Starts the deadline of the run, `timeout` milliseconds from now, or ends it if `timeout` is negative. Past the
    // deadline the pages stop: once that many milliseconds of the system's time have passed, interrupting a script that
    // is running then, even as the pages load, or once they would wait on a virtual clock (useVirtualTime) past that
    // many milliseconds from where it stands now and a margin, as pages that wait on timers without end do. A run that
    // ends there ends RunEnd_TimedOut. The deadline ends with the run (reset).
    void setTimeout(double timeout);

    // Sends the page a host's input through the view that presents it, at once, and runs the jobs that it queues. The
    // page's layout is brought up to date first, as a browser does before it hit tests an event. A position is in the
    // page's viewport, in CSS pixels.
    void input(Page* page, const PrAppEvent& event);

    // Readies the view that presents the page for a person to edit in: it shows its caret, which a host that compares
    // renders keeps out of them, and it uses the clipboard of `window`.
    void setInteractive(Page* page, PrAppWindow* window);

    // Returns true if the page is done in the sense that a reftest uses: its root element no longer has the class
    // `reftest-wait`.
    static bool finished(const Page* page);

    // Returns true if the page stopped the run (stopRun()), as a page loaded with Capture_Wait does once it is ready.
    static bool stopped(const Page* page);

    // Paints the page into `list`, in CSS pixels, as a viewport of `viewport` CSS pixels shows it in `media`, on
    // `display` for a user with `preferences`. Returns false if the page has no rendering.
    //
    // On the screen, the page paints over its canvas's color. In print, its pages are on US letter paper with no
    // margins until the document's @page rules change it. They stack down the viewport as a paged view shows them
    // (prHtmlViewSetPaged), the page gap apart (setPageGap), each on white paper, with nothing painted between them.
    //
    // Either media scrolls by the window's scroll offset and the user's input. The play, made by `player`, is in the
    // space that `transform` maps CSS pixels to, and draws what the player's plays name (prLayoutScenePlay). A paint
    // that starts fetches, as the first style that names an image does, waits for them and paints again.
    bool paint(Page* page, Media media, PrVec2 viewport, const PrAppDisplay& display,
        const PrAppUserPreferences& preferences, PrAffine2 transform, PrLayoutPlayer* player, PrDrawPlay* out);

    // Scrolls the page as a browser's compositor does, between paints: its viewport by `delta` CSS pixels, or with
    // `at`, as a user's wheel at that point of the viewport scrolls the containers there (prLayoutCompositorScrollAt),
    // the wheel going on with the last one's gesture if `continues`. Returns true if anything moved. The page has been
    // painted for the screen.
    bool scroll(Page* page, PrVec2 delta, const PrVec2* PR_NULLABLE at, bool continues);

    // Plays the scene that the page's last paint committed, with the offsets that its compositor scrolled since, as
    // paint plays it: a browser's frame between paints.
    void play(Page* page, PrAffine2 transform, PrLayoutPlayer* player, PrDrawPlay* out);

    // A page of a printed document: its picture, and its sheet as a writer takes it (PrDrawWriterPage), in CSS pixels
    // from the sheet's top left. The caller releases the picture.
    struct PrintedPage {
        const PrDrawPicture* picture;
        PrVec2 extent;
        PrRect bleed;
        PrRect trim;
    };

    // Prints the page's document for print media (css-page-3) on `display` for a user with `preferences`, and appends
    // its pages to `pages`. A page's box is `initial`, as a printer's paper and margins give it, until the document's
    // @page rules change it. The caller renders the pages at the display's pixel ratio. A print waits for the fetches
    // that it starts, as a paint does. Returns false if the page has no rendering. The view stays paged afterwards, so
    // that the next print in the same page box lays out only what changed, until a paint for the screen.
    bool print(Page* page, const PrLayoutPageBox& initial, const PrAppDisplay& display,
        const PrAppUserPreferences& preferences, std::vector<PrintedPage>& pages);

    // What writing a document made, and how long each phase took, in milliseconds.
    struct DocumentTimings {
        uint32_t pages;
        size_t bytes;
        double layout;          // style and layout, into pages for print, with the fetches that they start

        // The view's phases, by its profiling's scopes (pr/perf.h), which a build that does not profile lacks.
        double paint;           // the paint of every page
        double semantics;       // the document's semantic tree
        double write;           // the writer
        double file;            // the file's write
    };

    // Writes the page as a document of the writer `backend` (pr/draw_writer.h) to `path`, in `media`. A printed page's
    // box is `pageBox`, as a printer's paper and margins give it, until the document's @page rules change it. The
    // screen is laid out in a viewport of `viewport` CSS pixels. Either renders on the default display for the host's
    // user preferences. The document is tagged with the document's structure (pr/html_semantics.h) if its format tags
    // content, its streams are compressed, and the writer shares the host's workers. The host's renderer, if it has
    // one, renders in memory (prDrawRendererRendersInMemory), since the writer rasterizes with it and reads the page's
    // textures on its device. A format without pages writes a file for each page, named as documentFiles names them
    // (tools/shell/document_files.h), and removes the files of an earlier write that this one does not replace. Returns
    // false, saying why on stderr, if the page has no rendering or a file cannot be written. With `timings`, the call
    // reports what it made and how long each phase took. An archival document is its format's archival standard
    // (PrDrawWriterOptions::archival).
    bool writeDocument(Page* page, Media media, const PrLayoutPageBox& pageBox, PrVec2 viewport,
        PrDrawWriterBackend backend, bool archival, const std::filesystem::path& path,
        DocumentTimings* PR_NULLABLE timings = nullptr);

    // The threads that share the work of the host's pages with the thread that runs them, or null for none. Work that
    // the host runs between the pages' tasks, such as writing a document, may share them too.
    PrTaskPool* PR_NULLABLE workers() const;

    // Returns the title of the page's document, or empty.
    static std::string pageTitle(Page* page);

private:
    // Brings the view's document up to date with `prepare`, and again after the tasks that the fetches it started
    // deliver, until a pass runs none.
    void prepareWithFetches(PrHtmlView* view, void (*prepare)(PrHtmlView* view));

    // Lays the page's document out for the screen in a viewport of `viewport` CSS pixels, or as pages for print from
    // the page box `initial`, on `display` for a user with `preferences`, with what its fetches deliver. Returns the
    // view, or null if the page has no rendering.
    PrHtmlView* PR_NULLABLE prepareScreen(Page* page, PrVec2 viewport, const PrAppDisplay& display,
        const PrAppUserPreferences& preferences);
    PrHtmlView* PR_NULLABLE preparePrint(Page* page, const PrLayoutPageBox& initial, const PrAppDisplay& display,
        const PrAppUserPreferences& preferences);

    std::unique_ptr<HostState> state_;
};

} // namespace page_host

PR_ASSUME_NONNULL_END
