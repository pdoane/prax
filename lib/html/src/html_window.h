// The Window
//
// html - https://html.spec.whatwg.org/multipage/nav-history-apis.html#the-window-object
// html - https://html.spec.whatwg.org/multipage/timers-and-user-prompts.html#timers

#pragma once

#include "pr/count_of.h"
#include "pr/dom.h"
#include "pr/html.h"
#include "pr/html_custom_elements.h"
#include "pr/html_media_source.h"
#include "pr/html_page.h"
#include "pr/string_view.h"

#include "css/src/css_media.h"
#include "dom/src/dom_agent.h"
#include "dom/src/dom_node.h"
#include "html/src/html_history.h"
#include "html/src/html_storage.h"
#include "html/src/html_window_member.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct DomAgent;

// An object URL that names a media source, which the entry holds (media-source-2/#mediasource-object-url).
struct HtmlMediaSourceUrl {
    PrRawString url;
    PrHtmlMediaSource* source;
};

// A timeout or an interval waiting to run (html/#timers).
struct HtmlTimer {
    PrHtmlTimerHandler handler;
    PrClockTime deadline;   // the time on the window's clock at which the timer is due
    int32_t id;             // zero for a timer that no id names (htmlWindowRunAfterTimeout)
    int32_t interval;       // the milliseconds between the runs of an interval, or -1 for a timeout
    uint32_t nesting;       // html/#timer-nesting-level
    bool endless;           // set again each time it fires, for work that never ends (htmlWindowSetTimeout)
};

// A task queued to run after the current one (html/#queue-a-task).
struct HtmlTask {
    void (*run)(void* data);
    void* data;
    void (*PR_NULLABLE drop)(void* data);    // frees the data of a task that is cleared before it runs
    uint64_t order;                          // where the task stands among those that the agent's globals queued
    bool delaysLoad;                         // true if the load event waits for the task (html/#delay-the-load-event)
};

// An animation frame callback waiting for the next rendering opportunity (html/#list-of-animation-frame-callbacks).
struct HtmlFrameRequest {
    PrHtmlFrameRequestCallback callback;
    uint32_t handle;
};

// The rate of rendering opportunities, in frames per second, and the time between them in milliseconds.
constexpr double kHtmlFrameRate = 60;
constexpr double kHtmlFrameInterval = 1000.0 / kHtmlFrameRate;

// Declared below, and in html_media.h and html_pdf.cpp.
struct HtmlWindow;
struct HtmlMedia;
struct HtmlPdfViewer;
struct HtmlBrowsingContext;
struct HtmlPostResource;

// The flags of a sandboxing flag set (html/#sandboxing-flag-set). A set flag takes the capability away. Plugins, which
// no keyword lifts, keeps a sandboxed document from showing a PDF, in a navigable or in an object or embed element,
// since the PDF viewer does not honor the sandbox's other flags (whatwg/html#3958).
enum {
    HtmlSandboxFlag_Navigation = 1u << 0,
    HtmlSandboxFlag_AuxiliaryNavigation = 1u << 1,
    HtmlSandboxFlag_TopLevelNavigationWithoutActivation = 1u << 2,
    HtmlSandboxFlag_TopLevelNavigationWithActivation = 1u << 3,
    HtmlSandboxFlag_Plugins = 1u << 4,
    HtmlSandboxFlag_Origin = 1u << 5,
    HtmlSandboxFlag_Forms = 1u << 6,
    HtmlSandboxFlag_PointerLock = 1u << 7,
    HtmlSandboxFlag_Scripts = 1u << 8,
    HtmlSandboxFlag_AutomaticFeatures = 1u << 9,
    HtmlSandboxFlag_DocumentDomain = 1u << 10,
    HtmlSandboxFlag_PropagatesToAuxiliary = 1u << 11,
    HtmlSandboxFlag_Modals = 1u << 12,
    HtmlSandboxFlag_OrientationLock = 1u << 13,
    HtmlSandboxFlag_Presentation = 1u << 14,
    HtmlSandboxFlag_Downloads = 1u << 15,
    HtmlSandboxFlag_CustomProtocolsNavigation = 1u << 16,
    HtmlSandboxFlag_StorageAccessByUserActivation = 1u << 17,
    HtmlSandboxFlag_All = (1u << 18) - 1,
};
typedef uint32_t HtmlSandboxFlags;

// The keywords of the sandbox attribute (html/#attr-iframe-sandbox).
inline constexpr PrStringView kHtmlSandboxTokens[] = {
    "allow-top-navigation",
    "allow-top-navigation-by-user-activation",
    "allow-same-origin",
    "allow-forms",
    "allow-pointer-lock",
    "allow-scripts",
    "allow-popups",
    "allow-popups-to-escape-sandbox",
    "allow-modals",
    "allow-orientation-lock",
    "allow-presentation",
    "allow-downloads",
    "allow-top-navigation-to-custom-protocols",
    "allow-storage-access-by-user-activation",
};
constexpr uint32_t kHtmlSandboxTokenCount = uint32_t(countOf(kHtmlSandboxTokens));

// An opener policy value (html/#cross-origin-opener-policy-value).
enum {
    HtmlOpenerPolicy_UnsafeNone,
    HtmlOpenerPolicy_SameOriginAllowPopups,
    HtmlOpenerPolicy_SameOrigin,
    HtmlOpenerPolicy_SameOriginPlusCoep,    // same-origin, in a cross-origin isolated group
    HtmlOpenerPolicy_NoopenerAllowPopups,
};
typedef uint8_t HtmlOpenerPolicy;

// Returns true for same-origin and same-origin-plus-COEP, which isolate a document from every other origin.
inline bool htmlOpenerPolicyIsSameOrigin(HtmlOpenerPolicy policy) {
    return policy == HtmlOpenerPolicy_SameOrigin || policy == HtmlOpenerPolicy_SameOriginPlusCoep;
}

// Returns true if two serialized origins (html/#ascii-serialisation-of-an-origin) are the same origin. Every opaque
// origin serializes as "null", which cannot tell two of them apart, so an opaque origin never matches.
inline bool htmlOriginIsSame(PrStringView a, PrStringView b) {
    return a == b && a != "null";
}

// An iframe element and the window of the browsing context that it contains (html/#content-navigable).
struct HtmlFrame {
    PrDomElement* container;
    PrHtmlWindow* window;

    // The version of the content document's presentation (CssPresentation::version) when the container last took the
    // document's natural dimensions, or 0 for none. No other presentation has that version, and dimensions read at the
    // same version are the same.
    uint64_t sizedVersion;
};

// A request for an idle callback (requestidlecallback/#the-requestidlecallback-method).
struct HtmlIdleRequest {
    PrHtmlIdleRequestCallback callback;
    uint32_t handle;
    int32_t timer;      // the timer of the request's timeout, or zero if it has none
    uint32_t depth;     // how many idle callbacks in a row led to the request, each making the next one's request
    bool endless;       // true if so many led to it that the loop of callbacks may repeat forever (kIdleEndlessDepth)
};

// An image whose decode the window waits for. The window holds `element` (domNodeHold). `generation` and `url` identify
// the request that is decoded. `available` is true if that request was available when the wait began. `promise` is the
// decode() promise that waits for the decode, if any. `events` is the page whose load event waits for the decode, along
// with the event of the element's request, or null if no event waits.
struct HtmlImageDecode {
    PrDomElement* element;
    uint32_t generation;
    PrRawString url;
    bool available;
    PrHtmlPromise promise;              // `settle` is null if there is no promise
    PrHtmlPage* PR_NULLABLE events;
};

// The Window of a browsing context (html/#the-window-object). It is reference counted (DomCountedTarget): its page
// holds a reference while the window is its page's, and the script objects of the window and of its members hold
// references too, so that a window that its page has closed outlives the objects that name it.
struct HtmlWindow : DomCountedTarget {
    // The window's document (html/#concept-document-window), which the window holds. A window that its page closed
    // keeps the document that it had, which its page discarded, so that the objects that name the window read what it
    // showed.
    PrDomDocument* PR_NULLABLE document;

    PrDomAgent* agent;                        // the agent whose event loop runs the window (html/#relevant-agent)
    CssMediaEnvironment media;                // the environment that its document's media queries are evaluated against
    PrHtmlPreferenceObject preferences[PrHtmlPreference_Count];
    PrHtmlWindow* PR_NULLABLE parent;         // the window whose document holds the iframe of this window, held

    // The browsing context whose window this is or was, held (html_browsing_context.h).
    HtmlBrowsingContext* context;

    // The window whose document gave this window's about:blank document its origin (html/#determining-the-origin),
    // held, or null: for a top-level window opened by script, the opener's window, and for a document at about:blank
    // that another window's navigation committed, that window. A window without one takes its origin from its URL, or
    // from its parent.
    PrHtmlWindow* PR_NULLABLE creator;

    HtmlOpenerPolicy openerPolicy;            // its document's opener policy (html/#cross-origin-opener-policy)

    // True if its environment is a secure context (html/#secure-context). Its realm exposes [SecureContext] members by
    // this value, so it is fixed when its document commits, and a document of another secureness gets a new window.
    bool secureContext;

    HtmlSandboxFlags sandbox;                 // its document's active sandboxing flag set
    PrRawString domain;                       // the domain of the origin it is the source of, or null
    PrDomElement* PR_NULLABLE currentScript;  // the current script of its document (html/#dom-document-currentscript)
    RawArray<HtmlFrame> frames;               // the iframes of its document, each with its current window

    // The elements that block its document's rendering (html/#render-blocking-element-set), each held
    // (html_render_blocking.h).
    RawArray<PrDomElement* PR_NONNULL> renderBlocking;
    RawArray<HtmlMedia*> mediaElements;       // the media elements of its document, which it runs

    // The host's services for the document's canvases. The renderer presents the document, and its device holds the
    // canvas bitmaps. Without a renderer, canvases have no bitmaps. The rasterizer draws their pixels in memory, with
    // images decoded into its cache. The image codec encodes the bitmaps.
    PrDrawRenderer* PR_NULLABLE renderer;
    PrDrawRenderer* PR_NULLABLE rasterizer;
    PrTextureCache* PR_NULLABLE rasterizerTextures;
    const PrImageCodecSet* PR_NULLABLE images;

    PrMediaCodec* PR_NULLABLE mediaCodec;     // reads the resources of its document's media elements, or null
    PrAudioMixer* PR_NULLABLE mixer;          // plays the audio of its document's media elements, or null

    // The default User-Agent value of the host's fetcher (prFetchNetworkUserAgent), or empty without one, and the
    // navigator compatibility mode of the host.
    PrStringView userAgent;
    PrRawString referrer;                           // html/#dom-document-referrer, or the null string for none
    RawArray<PrRawString> objectUrls;               // the blob URLs that the window's scripts created and did not
                                                    // revoke
    RawArray<HtmlMediaSourceUrl> mediaSources;      // the blob URLs of media sources that the window's scripts created
    PrHtmlNavigatorCompatibilityMode navigatorCompatibilityMode;
    PrRawString languages;                          // the user's preferred languages, as the window's page has them

    // The clock's time of the last activation notification (html/#last-activation-timestamp), absent until the first
    // notification, and whether an API consumed the activation since.
    PrClockTime lastActivation;
    bool activationConsumed;

    bool inErrorReportingMode;                // true during an error event's dispatch (html/#report-an-exception)
    bool workDropped;                         // htmlWindowClearTasks ran: what is scheduled after is let go at once

    // The canvases whose bitmaps changed since they were last shown, which the next rendering update shows. Each holds
    // its element (domNodeHold).
    RawArray<PrDomElement*> canvases;

    // `textures` is the cache that realizes the images of the window's document, or null (PrHtmlHost::textures).
    // `imageDecodes` are the images whose realizations or decode() promises the following rendering updates settle
    // (htmlImagesShow).
    PrTextureCache* PR_NULLABLE textures;
    RawArray<HtmlImageDecode> imageDecodes;
    uint64_t decodeArrivals;                  // the arrivals of `textures` when `imageDecodes` were last checked
    bool decodesQueued;                       // true if a task that settles `imageDecodes` is queued (htmlImagesQueue)
    RawArray<HtmlTimer> timers;               // in the order in which they were set
    RawArray<HtmlTask> tasks;                 // in the order in which they were queued
    uint32_t taskHead;                        // the first task that has not run
    uint32_t delayingTasks;                   // the number of pending tasks that delay the load event
    uint32_t queuedRun;                       // the queued tasks that have run since anything else did
    RawArray<HtmlFrameRequest> frameRequests; // in the order in which they were requested

    // The requests that the running frame took over. A canceled request has a null invoke.
    RawArray<HtmlFrameRequest> frameRunning;

    const PrClock* clock;                  // the host's or its agent's (PrHtmlHost::clock)
    PrHtmlAnimationFrames animationFrames; // which animation frames the host's event loop runs
    PrClockTime lastFrame;                 // the clock's time of the last rendering update that rendered its document
    uint64_t renderedVersion;              // the presentation's version that the last rendering update ended with
    PrClockTime timeOrigin;                // hr-time-3/#sec-time-origin, on the clock
    double timeOriginWall;                 // the same moment of the system time, in milliseconds since the Unix epoch
    PrHtmlPerformance performance;
    PrHtmlScreenOrientation orientation;
    HtmlSessionHistory* history;                    // the session history of its top-level traversable
    uint64_t historyNavigable;                      // its navigable's number in the history (HtmlHistoryEntry)
    uint64_t historyDocument;                       // its document's number in the history, or 0 before it has one
    PrFetchEmbedderPolicy embedderPolicy;           // its document's embedder policy
    bool errorDocument;                             // true if its document is the error page of a failed navigation

    // True if its document displays inline content that doesn't have a DOM (html/#navigate-ua-inline): the error page
    // of a failed navigation, or the PDF viewer's document. Such a document has an opaque origin of its own.
    bool inlineContent;

    // The viewer of its document if that is a PDF viewer's document (html_pdf.h), which it owns, or null.
    HtmlPdfViewer* PR_NULLABLE pdfViewer;
    uint32_t historyGeneration;                     // changed each time its history state is set (prHtmlHistoryState)
    PrHtmlStorage storage[PrHtmlStorageKind_Count]; // by kind, whose providers are its host's

    // The custom element registry of the window's scripts, which each of the window's documents uses, and the registry
    // that the window owns, whose hooks those are when a script host gave it one (prHtmlWindowSetCustomElementHost).
    const PrDomCustomElementRegistry* PR_NULLABLE customElements;
    PrHtmlCustomElementRegistry* PR_NULLABLE customElementRegistry;

    int32_t nextTimerId;       // the id that the last timer was given
    uint32_t nextFrameHandle;  // the handle that the last frame request was given

    // The idle requests (requestidlecallback/#start-an-idle-period-algorithm). A request waits in `idleRequests` until
    // an idle period starts, which moves it to `idleRunnable`, so that a request made in an idle period waits for the
    // next one.
    RawArray<HtmlIdleRequest> idleRequests;
    RawArray<HtmlIdleRequest> idleRunnable;
    uint32_t nextIdleHandle;
    PrClockTime idleDeadline;  // the end of the current idle period, on the clock, or absent before the first
    bool runningIdle;          // true during an idle callback
    uint32_t runningIdleDepth; // the depth of the request whose callback runs (HtmlIdleRequest::depth)

    bool runningTask;          // true while a task or a timer's handler is on the stack

    // The timer whose handler is running, or 0, its nesting level, and whether the handler cleared it, which ends an
    // interval.
    int32_t runningTimer;
    uint32_t runningNesting;
    bool runningTimerCleared;

    // True if the loaded document has not been revealed yet, and is to be revealed at the next rendering update
    // (html/#has-been-revealed).
    bool revealing;

    // True for the window of an animated SVG image, whose rendering updates the page that shows the image runs
    // (html_svg_image.h), rather than its own event loop.
    bool driven;

    bool streaming;            // true while its document's input is still arriving and its parser is still running
};

// Sets a timer to run `handler` after `timeout` milliseconds, and every `timeout` milliseconds after that if it
// `repeats` (html/#timer-initialisation-steps), and returns its id. The id is positive and not in use by another timer.
// A timer nested more than five deep in the handlers of timers waits at least 4 milliseconds. An `endless` timer is one
// of a series that never ends, such as the time updates of media that plays in a loop. Like an animation that runs
// forever, it does not keep the window from being idle (htmlWindowIsIdle).
int32_t htmlWindowSetTimeout(PrHtmlWindow* window, const PrHtmlTimerHandler* handler, int32_t timeout, bool repeats,
    bool endless);

// Cancels the timer `id` and releases its handler. Does nothing if no timer has that id.
void htmlWindowClearTimeout(PrHtmlWindow* window, int32_t id);

// Sets a timer that no id names to run `handler` after `milliseconds` (html/#run-steps-after-a-timeout).
void htmlWindowRunAfterTimeout(PrHtmlWindow* window, const PrHtmlTimerHandler* handler, double milliseconds);

// Returns true if the window's document is render-blocked (html/#render-blocked). This is an HTML document that is
// still parsing its head, which may yet add a sheet that its first rendering needs, or that is waiting for a sheet that
// its parser added there. The rendering of a render-blocked document is not updated.
bool htmlWindowRenderBlocked(const PrHtmlWindow* window);

// Returns the time now on the window's clock, its host's or its agent's (PrHtmlHost::clock).
PrClockTime htmlWindowClockNow(const PrHtmlWindow* window);

// Creates a window, with none of its document's state, and the objects that it presents as members. The caller holds
// the one reference (domEventTargetRelease). The last release frees the window, whose tasks, listeners and document
// must be gone by then.
PrHtmlWindow* htmlWindowCreate(void);

// Restarts the window's clock, as for the global object of a new document. The new time origin is the current time, and
// so is the time of the last rendering update (htmlWindowFrameTime).
void htmlWindowStartClock(PrHtmlWindow* window);

// Moves the window's time origin back to `origin`, the start of the navigation of its document, on the window's clock
// (hr-time-3/#sec-time-origin). Frame times stay where they are.
void htmlWindowBackdateClock(PrHtmlWindow* window, PrClockTime origin);

// Revokes the blob URLs that the window's scripts created, as the window closes (FileAPI/#lifeTime).
void htmlWindowRevokeObjectUrls(PrHtmlWindow* window);

// Returns the milliseconds since the window's time origin, coarsened (hr-time-3/#dfn-coarsen-time)
// (hr-time-3/#dom-performance-now).
double htmlWindowNow(const PrHtmlWindow* window);

// Coarsens a time to 100 microseconds, as hr-time-3/#dfn-coarsen-time specifies for a context that is not cross-origin
// isolated, as every context is.
double htmlCoarsen(double milliseconds);

// Returns the milliseconds from the window's time origin to `time`, on the window's clock, coarsened as htmlWindowNow
// is.
double htmlWindowTimeFromClock(const PrHtmlWindow* window, PrClockTime time);

// Returns the time of the last rendering update that rendered the window's document (PrHtmlWindow::lastFrame), as
// htmlWindowNow measures it.
double htmlWindowFrameTime(const PrHtmlWindow* window);

// Returns true if the next rendering opportunity of the window's top-level window would update the rendering of a
// document of its frame tree, whether or not its event loop runs its updates (PrHtmlWindow::driven), and runs a
// rendering update of a top-level window at `now` on its clock (html/#update-the-rendering), which renders the
// documents of its frames too.
bool htmlWindowWantsFrame(const PrHtmlWindow* window);
void htmlWindowRunFrame(PrHtmlWindow* window, PrClockTime now);

// Returns true if the last rendering update of the window's top-level window left each document of its frame tree as it
// now is: none is render-blocked, and none changed (cssPresentationIsCurrent) or awaits a rendering update's steps
// since. A document that changes with time, as its animations, smooth scrolls, events and frame requests change it, is
// settled by the update that shows that time.
bool htmlWindowSettled(const PrHtmlWindow* window);

// Queues `run` with `data` in a task. `drop` frees `data` if the task is cleared before it runs. If `delaysLoad` is
// set, the document's load event waits for the task.
void htmlWindowQueueTask(PrHtmlWindow* window, void (*run)(void* data), void* data,
    void (*PR_NULLABLE drop)(void* data) = nullptr, bool delaysLoad = false);

// Returns the origin of the window's document (html/#concept-origin), serialized
// (html/#ascii-serialisation-of-an-origin). This is the origin of the document's URL, or the origin of the parent
// window for a document at about:blank or about:srcdoc, or an opaque origin of its own for a document that is sandboxed
// into one (HtmlSandboxFlag_Origin) or displays inline content (PrHtmlWindow::inlineContent).
PrRawString htmlWindowOrigin(const PrHtmlWindow* window);

// Returns true if the window's document has an opaque origin of its own rather than an inherited one, because it is
// sandboxed or displays inline content that doesn't have a DOM (html/#navigate-ua-inline).
bool htmlWindowHasOwnOpaqueOrigin(const PrHtmlWindow* window);

// Returns the flags that a sandbox attribute's value sets (html/#parse-a-sandboxing-directive): every flag, except
// those that its tokens allow.
HtmlSandboxFlags htmlSandboxParse(PrStringView value);

// Returns true if the sandbox of `source` lets it navigate `target` (html/#allowed-to-navigate). A sandboxed document
// navigates itself and the frames inside it, and its top-level traversable only as its sandbox's top-level navigation
// flags allow. A frame of another origin than its top-level traversable navigates it only with sticky activation or a
// sandbox that grants allow-top-navigation.
bool htmlWindowAllowedToNavigate(const PrHtmlWindow* source, const PrHtmlWindow* target);

// Returns true if two windows' documents have the same origin-domain (html/#same-origin-domain): the same origin and no
// domain set on either, or the same scheme and the same domain set on both.
bool htmlWindowIsSameOriginDomain(const PrHtmlWindow* a, const PrHtmlWindow* b);

// Returns the effective domain of the window's origin (html/#concept-origin-effective-domain): its domain if one is
// set, or else its host, or the null view for an opaque origin.
PrStringView htmlWindowEffectiveDomain(const PrHtmlWindow* window);

// Sets the domain of the window's origin (html/#concept-origin-domain), which every window of that origin shares.
void htmlWindowSetDomain(PrHtmlWindow* window, PrStringView domain);

// Returns true if two windows' documents have the same origin (html/#same-origin).
bool htmlWindowIsSameOrigin(const PrHtmlWindow* a, const PrHtmlWindow* b);

// Returns true if the window's document has the origin of `url` (html/#same-origin).
bool htmlWindowIsSameOriginAsUrl(const PrHtmlWindow* window, const PrUrl* url);

// How long an activation notification gives a window transient activation, in milliseconds
// (html/#transient-activation-duration).
constexpr double kHtmlTransientActivationDuration = 5000;

// Sets the last activation timestamp of the descendants of `window` that have its origin to `now`.
void htmlWindowNotifyDescendants(PrHtmlWindow* window, PrClockTime now);

// Consumes the transient activation of every window in the tree of `window` (html/#consume-user-activation).
void htmlWindowConsumeActivation(PrHtmlWindow* window);

// Implements prHtmlWindowRequestIdleCallback, prHtmlWindowCancelIdleCallback and prHtmlWindowIdleTimeRemaining.
uint32_t htmlWindowRequestIdleCallback(PrHtmlWindow* window, const PrHtmlIdleRequestCallback* callback, uint32_t timeout);
void htmlWindowCancelIdleCallback(PrHtmlWindow* window, uint32_t handle);
double htmlWindowIdleTimeRemaining(const PrHtmlWindow* window, PrClockTime deadline);

// Requests that `callback` run at the next rendering opportunity, and returns the request's handle.
uint32_t htmlWindowRequestAnimationFrame(PrHtmlWindow* window, const PrHtmlFrameRequestCallback* callback);

// Cancels the request `handle` and releases its callback, even while its frame runs.
void htmlWindowCancelAnimationFrame(PrHtmlWindow* window, uint32_t handle);

// Drops every task, timer and frame request without running it, as the window closes or its script engine goes, and
// lets go at once of what is scheduled after, which would never run: script that holds the window's WindowProxy can
// still schedule work on it.
void htmlWindowClearTasks(PrHtmlWindow* window);

// Returns true if nothing is pending except the rendering updates that animations and playing media want.
bool htmlWindowIsIdle(const PrHtmlWindow* window);

// Returns true if the window's document is fully active (html/#fully-active): it is its browsing context's document,
// and each ancestor's browsing context still holds an iframe of the window. A window that its page closed is not.
bool htmlWindowIsFullyActive(const PrHtmlWindow* window);

// Returns the number of milliseconds until the next task can run: zero if one can run already, and -1 if there is none.
// A queued task can run immediately, and a timer once it is due. A rendering update can run at the next rendering
// opportunity if there are frame requests or the document is to be revealed.
double htmlWindowNextTaskDelay(const PrHtmlWindow* window);

// The order of the window's oldest queued task among the tasks of its agent, or kDomTaskOrderNone if none is queued.
uint64_t htmlWindowFirstTaskOrder(const PrHtmlWindow* window);

// Runs the first queued task. If no task is queued, runs whichever of the timers and the rendering opportunity is due
// first. The rendering opportunity reveals the document (html/#reveal) and runs the animation frame callbacks
// (html/#run-the-animation-frame-callbacks). Returns false if nothing ran, which includes a call from inside a task.
bool htmlWindowRunTask(PrHtmlWindow* window);

// Runs a task as htmlWindowRunTask does, from inside a task too, which waits for it as a task that spins the event loop
// waits (html/#spin-the-event-loop).
bool htmlWindowSpinTask(PrHtmlWindow* window);

// Runs the queued tasks in order until none of them delays the load event. This is the spin of the event loop that
// html/#the-end performs before the load event, except that it leaves the timers and rendering alone.
void htmlWindowRunLoadDelaying(PrHtmlWindow* window);

// Returns the window of the browsing context that `container` contains, or null for an element that contains none.
PrHtmlWindow* PR_NULLABLE htmlFrameWindow(const PrDomElement* container);

// Returns the element that contains the browsing context of `document`, such as its iframe, or null for a top-level
// document or a document that its browsing context no longer shows.
PrDomElement* PR_NULLABLE htmlFrameContainer(const PrDomDocument* document);

// Returns the top-level window of `window`: the window whose document no frame holds.
PrHtmlWindow* htmlTopWindow(PrHtmlWindow* window);
const PrHtmlWindow* htmlTopWindow(const PrHtmlWindow* window);

// Returns the window of the frame at `index` among the window's frames in the tree order of their containers.
PrHtmlWindow* PR_NULLABLE htmlWindowFrameInTreeOrder(const PrHtmlWindow* window, uint32_t index);

// Returns the first element in tree order that is a named object for `name` (html/#named-access-on-the-window-object).
// Such an element has the id `name`, or is an HTML embed, form, img or object element whose name attribute is `name`.
// Returns null for an empty `name`.
PrDomElement* PR_NULLABLE htmlWindowNamedObject(PrHtmlWindow* window, PrStringView name);

// Returns the element of the document that `fragment`, a URL's fragment without its `#`, indicates
// (html/#select-the-indicated-part): one that it names as written, or else percent-decoded. Returns null where it names
// none, and sets `top` if the part is then the top of the document instead, for an empty fragment or "top".
PrDomElement* PR_NULLABLE htmlIndicatedElement(PrDomDocument* document, PrStringView fragment, bool* top);

// Scrolls to the part of the window's document that its URL's fragment indicates, which becomes the document's target
// element (html/#scroll-to-the-fragment-identifier).
void htmlWindowScrollToFragment(PrHtmlWindow* window);

// Navigates `window` to `url` (html/#navigate), which the call takes. `source` is the window that starts the
// navigation. A URL that differs from the document's only in a fragment, without `post`, navigates to that fragment
// (html/#navigate-fragid). Any other URL navigates through htmlPageNavigate with `referrerPolicy`, sending `post` with
// POST if it is not null. Returns NotAllowed if `source` may not navigate `window` (htmlWindowAllowedToNavigate), and
// NotSupported if the host does not navigate.
PrStatus htmlWindowNavigate(PrHtmlWindow* window, PrHtmlWindow* source, PrUrl* url, PrHtmlHistoryHandling handling,
    PrFetchReferrerPolicy referrerPolicy, const HtmlPostResource* PR_NULLABLE post = nullptr);

// Returns the target of an a, area or form element (html/#get-an-element's-target): `target` unless it is the null
// view, or else the element's target attribute, or else that of the first base element of its document that has one. A
// value that looks like dangling markup means a new browsing context.
PrStringView htmlElementTarget(const PrDomElement* element, PrStringView target = PrStringView{nullptr, 0});

// Returns true if an a, area or form element opens what it navigates without an opener
// (html/#get-an-element's-noopener): if its rel says so, or if `target`, its target, names a new browsing context and
// its rel does not ask for an opener.
bool htmlElementNoopener(const PrDomElement* element, PrStringView target);

// Follows the hyperlink of the a, area or SVG a element `element` of the window's document
// (html/#following-hyperlinks-2) in the browsing context that its target chooses. The request for the document has the
// referrer policy that the element's referrerpolicy attribute gives, or no-referrer if its rel attribute has
// noreferrer.
void htmlWindowFollowHyperlink(PrHtmlWindow* window, PrDomElement* element);

} // namespace pr_impl

// C opaque types
struct PrHtmlWindow : pr_impl::HtmlWindow {};

PR_ASSUME_NONNULL_END
