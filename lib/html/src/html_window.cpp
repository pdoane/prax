// The Window.
//
// html - https://html.spec.whatwg.org/multipage/timers-and-user-prompts.html#timers

#include "html/src/html_window.h"

#include "pr/ascii.h"
#include "pr/css_intersection_observer.h"
#include "pr/css_presentation.h"
#include "pr/css_resize_observer.h"
#include "pr/css_view.h"
#include "pr/float.h"
#include "pr/html.h"
#include "pr/string_ops.h"
#include "pr/time.h"
#include "pr/url.h"
#include "pr/url_percent.h"

#include "css/src/css_presentation.h"
#include "css/src/css_presentation_hooks.h"
#include "css/src/css_root.h"
#include "css/src/css_view.h"
#include "dom/src/dom_agent.h"
#include "dom/src/dom_collection.h"
#include "dom/src/dom_element_state.h"
#include "dom/src/dom_event.h"
#include "html/src/html_browsing_context.h"
#include "html/src/html_canvas.h"
#include "html/src/html_custom_elements.h"
#include "html/src/html_document.h"
#include "html/src/html_focus.h"
#include "html/src/html_interface.h"
#include "html/src/html_link.h"
#include "html/src/html_media.h"
#include "html/src/html_media_source.h"
#include "html/src/html_page.h"
#include "html/src/html_pdf.h"
#include "html/src/html_render_blocking.h"
#include "html/src/html_svg_image.h"
#include "html/src/html_view.h"

namespace pr_impl {

namespace {

// The flags that each of kHtmlSandboxTokens clears, by token.
constexpr HtmlSandboxFlags kAllowed[kHtmlSandboxTokenCount] = {
    HtmlSandboxFlag_TopLevelNavigationWithoutActivation | HtmlSandboxFlag_TopLevelNavigationWithActivation,
    HtmlSandboxFlag_TopLevelNavigationWithActivation,
    HtmlSandboxFlag_Origin,
    HtmlSandboxFlag_Forms,
    HtmlSandboxFlag_PointerLock,
    HtmlSandboxFlag_Scripts | HtmlSandboxFlag_AutomaticFeatures,
    HtmlSandboxFlag_AuxiliaryNavigation,
    HtmlSandboxFlag_PropagatesToAuxiliary,
    HtmlSandboxFlag_Modals,
    HtmlSandboxFlag_OrientationLock,
    HtmlSandboxFlag_Presentation,
    HtmlSandboxFlag_Downloads,
    HtmlSandboxFlag_CustomProtocolsNavigation,
    HtmlSandboxFlag_StorageAccessByUserActivation,
};

uint32_t timerIndex(const PrHtmlWindow* window, int32_t id) {
    for (uint32_t i = 0; i < window->timers.count; ++i) {
        if (window->timers.data[i].id == id)
            return i;
    }
    return window->timers.count;
}

uint32_t nextTimerIndex(const PrHtmlWindow* window) {
    uint32_t index = window->timers.count;
    for (uint32_t i = 0; i < window->timers.count; ++i) {
        if (index == window->timers.count || window->timers.data[i].deadline < window->timers.data[index].deadline)
            index = i;
    }
    return index;
}

void release(const PrHtmlTimerHandler& handler) {
    if (handler.release != nullptr)
        handler.release(handler.context);
}

void release(const PrHtmlFrameRequestCallback& callback) {
    if (callback.release != nullptr)
        callback.release(callback.context);
}

void release(const PrHtmlIdleRequestCallback& callback) {
    if (callback.release != nullptr)
        callback.release(callback.context);
}

// Returns the time of the next rendering opportunity. Any frame requests run at that time.
PrClockTime nextFrame(const PrHtmlWindow* window) {
    return window->lastFrame + kHtmlFrameInterval;
}

// Returns the presentation of the window's document, or null if there is none.
PrCssPresentation* PR_NULLABLE presentationOf(const PrHtmlWindow* window) {
    const PrDomDocument* document = window->document;
    PrCssPresentation* presentation = document != nullptr ? cssPresentationOf(document) : nullptr;
    return presentation != nullptr ? presentation : nullptr;
}

// Returns true if the document's presentation changed since the last rendering update ended. A layout outside a
// rendering update, such as a script's layout query or a host's update, can leave the presentation with no pending work
// while the update's steps, such as the observers, have not yet seen the change.
bool changedSinceFrame(const PrHtmlWindow* window, const PrCssPresentation* presentation) {
    return presentation->version != window->renderedVersion;
}

// Returns true if a rendering update has steps to run for the window's document that a script observes: a top-level
// document's autofocus candidates to flush, or resize or intersection observations to compute for the first time. The
// observations are computed from a presentation, so a window without one awaits none.
bool awaitsRenderingSteps(const PrHtmlWindow* window) {
    PrDomDocument* document = window->document;
    return document != nullptr && ((window->parent == nullptr && htmlFocusHasAutofocus(document)) ||
        (presentationOf(window) != nullptr && (prCssDocumentResizeObservationsPending(document) ||
            prCssDocumentIntersectionObservationsPending(document))));
}

// Returns true if a frame that runs every animation frame (PrHtmlAnimationFrames_All) would show nothing new: no
// animation runs, and no canvas, video, animated image or rendering step wants a frame.
bool showsNothingNew(const PrHtmlWindow* window, PrCssPresentation* presentation) {
    const PrHtmlPage* page = window->document != nullptr ? htmlDocumentPage(window->document) : nullptr;
    return !prCssPresentationIsAnimating(presentation) && window->canvases.count == 0 && !htmlMediaWantsFrame(window) &&
        !awaitsRenderingSteps(window) && (page == nullptr || !htmlSvgImagesWantFrame(page));
}

// Returns the top-level window of the window's frame tree, whose rendering updates render the window's document.
PrHtmlWindow* topOf(PrHtmlWindow* window) {
    while (window->parent != nullptr)
        window = window->parent;
    return window;
}
const PrHtmlWindow* topOf(const PrHtmlWindow* window) {
    return topOf(const_cast<PrHtmlWindow*>(window));
}

// Returns true if `fn` returns true for the window or for a window of its frames, or of theirs.
template <typename Fn>
bool anyInTree(const PrHtmlWindow* window, Fn fn) {
    if (fn(window))
        return true;
    for (uint32_t i = 0; i < window->frames.count; ++i) {
        if (anyInTree(window->frames.data[i].window, fn))
            return true;
    }
    return false;
}

// Returns the view that shows the top-level window's browsing context (html_view.h), or null if none does.
HtmlView* PR_NULLABLE viewOf(const PrHtmlWindow* top) {
    const PrHtmlPage* page = top->document != nullptr ? htmlDocumentPage(top->document) : nullptr;
    return page != nullptr ? page->view : nullptr;
}

// Returns the number of frame intervals from `lastFrame`, the last frame of the window's frame tree, to the next
// rendering opportunity that runs a frame for the window's document. This is normally one, the next opportunity.
// Suppose that a frame would change nothing but the styles that animations animate, and either the window runs only the
// frames that are observed (PrHtmlAnimationFrames_Observed) or a frame would show nothing new (showsNothingNew), as
// when only an animation event ahead wants one. Then it is the number to the last opportunity at or before the next
// animation event or timer, on the same grid, so that the frame that runs then sees the same state that it would have
// seen otherwise. A frame whose rendering steps deliver observations (awaitsRenderingSteps) runs the page's callbacks,
// so it is never put off.
double framesToDueOf(const PrHtmlWindow* window, PrClockTime lastFrame) {
    PrCssPresentation* presentation = presentationOf(window);
    if (window->frameRequests.count != 0 || window->revealing || window->taskHead != window->tasks.count ||
            presentation == nullptr || cssPresentationHasWork(presentation) || changedSinceFrame(window, presentation) ||
            awaitsRenderingSteps(window))
        return 1;
    if (window->animationFrames != PrHtmlAnimationFrames_Observed && !showsNothingNew(window, presentation))
        return 1;
    double event = cssAnimateNextEventTime(presentation->document);
    PrClockTime target = event >= 0 ? window->timeOrigin + event : prClockTimeNone();
    uint32_t timer = nextTimerIndex(window);
    if (timer != window->timers.count)
        target = prClockTimeEarliest(target, window->timers.data[timer].deadline);
    if (prClockTimeIsNone(target))
        return 1;
    double frames = prF64Floor((target - lastFrame) / kHtmlFrameInterval);
    return frames > 1 ? frames : 1;
}

// Returns true if the next rendering opportunity updates the rendering of the window's document. It does if there are
// frame requests, if the document is to be revealed, if it awaits the steps of a rendering update
// (awaitsRenderingSteps), if its animations are running or have an event ahead, such as an SVG animation's begin, if
// scroll or animation events are due, if a canvas or a video shows a picture that is out of date, if an animated SVG
// image that it shows wants an update, or if its styles changed, since the last update ended (changedSinceFrame). An
// opportunity before an animation event ahead may run no frame (framesToDueOf).
bool rendersNext(const PrHtmlWindow* window) {
    if (htmlWindowRenderBlocked(window))
        return false;
    PrCssPresentation* presentation = presentationOf(window);
    const PrHtmlPage* page = window->document != nullptr ? htmlDocumentPage(window->document) : nullptr;
    return window->frameRequests.count != 0 || window->revealing || window->canvases.count != 0 ||
        htmlImagesWantFrame(window) || htmlMediaWantsFrame(window) || awaitsRenderingSteps(window) ||
        (page != nullptr && htmlSvgImagesWantFrame(page)) || (presentation != nullptr &&
            (prCssPresentationIsAnimating(presentation) || cssPresentationHasWork(presentation) ||
                changedSinceFrame(window, presentation) || cssAnimateNextEventTime(presentation->document) >= 0));
}

// Returns true if the next rendering opportunity of the top-level window updates the rendering of a document of its
// frame tree, or its view wants one, whether or not its event loop runs its updates (PrHtmlWindow::driven).
bool treeRendersNext(const PrHtmlWindow* top) {
    HtmlView* view = viewOf(top);
    if (view != nullptr && htmlViewWantsFrame(view))
        return true;
    return anyInTree(top, [](const PrHtmlWindow* window) { return rendersNext(window); });
}

// Returns the number of frame intervals from the top-level window's last frame to the next rendering opportunity that
// runs a frame: the least that a document of its frame tree waits (framesToDueOf), or one if its view wants a frame.
double framesToDue(const PrHtmlWindow* top) {
    HtmlView* view = viewOf(top);
    if (view != nullptr && htmlViewWantsFrame(view))
        return 1;
    double least = -1;
    anyInTree(top, [&](const PrHtmlWindow* window) {
        if (!rendersNext(window))
            return false;
        double frames = framesToDueOf(window, top->lastFrame);
        least = least < 0 || frames < least ? frames : least;
        return least == 1;
    });
    return least > 1 ? least : 1;
}

// Returns the time of the next rendering opportunity of the top-level window that runs a frame (framesToDue).
PrClockTime frameDue(const PrHtmlWindow* top) {
    double frames = framesToDue(top);
    return frames > 1 ? top->lastFrame + frames * kHtmlFrameInterval : nextFrame(top);
}

// Returns true if the window's event loop runs a rendering update at its next rendering opportunity. Only a top-level
// window's loop runs them, each rendering its frames' documents too, and a driven window's loop runs none.
bool wantsFrame(const PrHtmlWindow* window) {
    return window->parent == nullptr && !window->driven && treeRendersNext(window);
}

// Implements html/#reveal: the first rendering update of a document notifies its window that the document is revealed.
void reveal(PrHtmlWindow* window) {
    if (!window->revealing)
        return;
    window->revealing = false;
    PrDomEventInit init = prDomEventInitDefault();
    init.timeStamp = htmlWindowClockNow(window);
    PrHtmlPageRevealEvent* event = domEventCreate<PrHtmlPageRevealEvent>("pagereveal", init, PrDomEventKind_PageReveal);
    event->trusted = true;
    domEventDispatch(window, event);
    domEventRelease(event);
}

// Reports that resize observations went undelivered (resize-observer-1/#deliver-resize-loop-error-notification), in the
// same way that html/#report-the-exception reports an exception: with an ErrorEvent at the window.
void reportResizeLoopError(PrHtmlWindow* window) {
    PrHtmlErrorEventInit init = prHtmlErrorEventInitDefault();
    init.event.cancelable = true;
    init.event.timeStamp = htmlWindowClockNow(window);
    init.message = "ResizeObserver loop completed with undelivered notifications.";
    PrHtmlErrorEvent* event = prHtmlErrorEventCreate("error", &init);
    event->trusted = true;
    domEventDispatch(window, event);
    domEventRelease(event);
}

// Delivers the entries of the document's intersection observers
// (intersection-observer/#queue-intersection-observer-task).
void notifyIntersectionObservers(void* data) {
    PrHtmlWindow* window = static_cast<PrHtmlWindow*>(data);
    if (window->document != nullptr)
        prCssDocumentNotifyIntersectionObservers(window->document);
}

// Fires change at the window's screen orientation if its type changed since the last rendering update
// (screen-orientation/#dfn-screen-orientation-change-steps).
void updateScreenOrientation(PrHtmlWindow* window) {
    PrHtmlScreenOrientation* orientation = prHtmlWindowScreenOrientation(window);
    PrHtmlOrientationType type = prHtmlScreenOrientationType(orientation);
    if (type == orientation->reported)
        return;
    orientation->reported = type;
    domEventFire(orientation, "change", htmlWindowClockNow(window));
}

// Appends to `out` the windows whose documents a rendering update of the top-level window `top` renders
// (html/#update-the-rendering's docs), each with a reference: `top`'s and those of its frames, and of theirs, each
// after the window around it and in the shadow-including tree order of their iframes. A render-blocked document is left
// out.
void renderedWindows(PrHtmlWindow* top, RawArray<PrHtmlWindow*>& out) {
    PrHtmlPage* page = top->document != nullptr ? htmlDocumentPage(top->document) : nullptr;
    if (page == nullptr)
        return;
    RawArray<PrHtmlPage*> pages;
    pages.push(page);
    RawArray<PrHtmlPage*> frames;
    while (pages.count != 0) {
        PrHtmlPage* at = pages.last();
        pages.pop();
        if (!htmlWindowRenderBlocked(at->window)) {
            domEventTargetRetain(at->window);
            out.push(at->window);
        }
        frames.clear();
        htmlPageFrames(at, &frames);
        for (uint32_t i = frames.count; i-- != 0;)
            pages.push(frames.data[i]);
    }
    frames.reset();
    pages.reset();
}

// Returns true if the window's document is still rendered by the update that started with it: a step before may have
// removed its frame, replaced its document, or blocked its rendering.
bool stillRendered(const PrHtmlWindow* window) {
    return window->document != nullptr && htmlWindowIsFullyActive(window) && !htmlWindowRenderBlocked(window);
}

// Runs a rendering update of the top-level window `top` (html/#update-the-rendering), which renders its document and
// those of its frames, of theirs, and so on, together, so that a frame shows them all as of the same moment. Each step
// runs for each document in turn (renderedWindows) before the next step starts. The view, if any, applies what it took
// in. Each document is revealed, a top-level document flushes its autofocus candidates, its screen orientation fires
// change if it changed, its scroll events are fired, and its animations are updated and fire their events. Then
// html/#run-the-animation-frame-callbacks runs the callbacks that were requested before the update started, each with
// the frame's time. A callback canceled before its turn does not run. Then each document is settled for the frame, a
// frame's after the document around it, which sizes the frame's viewport: its styles and layout, its resize observers
// with the boxes whose sizes changed, its stale timelines and the animations that the frame makes ready
// (prCssPresentationSettle). Then in each document a focused element that is no longer focusable loses the focus. The
// script that runs after a document settled, a frame's resize observer that changes the document around the frame or
// the focus's blur, is settled again in every document before the intersection observations are computed, whose entries
// wait for a task, and a PDF viewer finds the page most in view. No script runs after that, and the view shows the
// documents as they now are.
void runFrame(PrHtmlWindow* top, PrClockTime now) {
    RawArray<PrHtmlWindow*> windows;
    renderedWindows(top, windows);
    top->lastFrame = now;
    for (PrHtmlWindow* window : windows)
        window->lastFrame = now;
    HtmlView* view = viewOf(top);
    if (view != nullptr)
        htmlViewBeginFrame(view);
    // Runs `step` for each window whose document the update still renders.
    auto each = [&](auto step) {
        for (PrHtmlWindow* window : windows) {
            if (stillRendered(window))
                step(window);
        }
    };
    each([](PrHtmlWindow* window) { reveal(window); });
    if (stillRendered(top))
        htmlFocusFlushAutofocus(top->document);
    each([](PrHtmlWindow* window) { updateScreenOrientation(window); });
    // The smooth scrolls move to the frame's time, and their scroll events are among those that the steps fire.
    each([](PrHtmlWindow* window) {
        if (PrCssPresentation* presentation = presentationOf(window)) {
            cssPresentationStepSmoothScrolls(presentation, window->lastFrame);
            cssPresentationRunScrollSteps(presentation);
        }
    });
    // The animated images that the documents show run their updates, and their painters draw again if they changed.
    each([&](PrHtmlWindow* window) {
        PrHtmlPage* page = htmlDocumentPage(window->document);
        PrCssPresentation* presentation = presentationOf(window);
        if (page != nullptr && htmlSvgImagesFrame(page, now) && presentation != nullptr)
            cssPresentationPaintersChanged(presentation);
    });
    // web-animations-1/#update-animations-and-send-events: the documents' animations move to the frame's time, and fire
    // the events for what that changed. The microtasks that the update queued, as its finish notifications are, run
    // before the events are sent.
    each([](PrHtmlWindow* window) {
        if (PrCssPresentation* presentation = presentationOf(window)) {
            prCssPresentationSetTime(presentation, htmlWindowFrameTime(window));
            prDomAgentPerformMicrotaskCheckpoint(window->agent);
            cssPresentationSendAnimationEvents(presentation);
        }
    });
    each([](PrHtmlWindow* window) {
        double time = htmlWindowFrameTime(window);
        window->frameRunning = window->frameRequests;
        window->frameRequests = {};
        for (uint32_t i = 0; i < window->frameRunning.count; ++i) {
            PrHtmlFrameRequestCallback callback = window->frameRunning.data[i].callback;
            if (callback.invoke == nullptr)
                continue;
            window->frameRunning.data[i].callback.invoke = nullptr;
            callback.invoke(callback.context, time);
            release(callback);
        }
        window->frameRunning.reset();
    });
    // The canvases that the callbacks and the tasks before them drew show what they drew.
    each([](PrHtmlWindow* window) {
        htmlCanvasShow(window);
        htmlMediaShow(window);
        htmlImagesShow(window);
        htmlPdfFrame(window);
        if (PrHtmlPage* page = htmlDocumentPage(window->document))
            htmlPageRenderEmbeds(page);
    });
    // The resize observers see the settled layout, and what their callbacks change is settled again. The style changes
    // start their transitions here.
    each([](PrHtmlWindow* window) {
        PrCssPresentation* presentation = presentationOf(window);
        if (presentation == nullptr)
            return;
        prCssPresentationSettle(presentation);
        if (prCssDocumentBroadcastResizeObservations(window->document, prHtmlWindowDevicePixelRatio(window)))
            reportResizeLoopError(window);
        prCssPresentationSettle(presentation);
    });
    each([](PrHtmlWindow* window) { htmlFocusFixup(window->document); });
    each([](PrHtmlWindow* window) {
        if (PrCssPresentation* presentation = presentationOf(window))
            prCssPresentationSettle(presentation);
    });
    // The intersection observations see each document's last layout, which the update has rendered from then on
    // (changedSinceFrame), before the view shows it.
    each([](PrHtmlWindow* window) {
        if (prCssDocumentUpdateIntersectionObservations(window->document, htmlWindowFrameTime(window)))
            htmlWindowQueueTask(window, notifyIntersectionObservers, window);
        htmlPdfFrameLaidOut(window);
        if (PrCssPresentation* presentation = presentationOf(window))
            window->renderedVersion = presentation->version;
    });
    if (view != nullptr && viewOf(top) == view)
        htmlViewPresent(view);
    // The elements pending removal from the top layer that the rendering no longer shows there leave it, last of the
    // update's steps (html/#update-the-rendering).
    each([](PrHtmlWindow* window) {
        if (PrCssPresentation* presentation = presentationOf(window))
            cssPresentationProcessTopLayerRemovals(presentation);
    });
    // Each page's host learns that the update rendered its document (PrHtmlHost::rendered).
    each([](PrHtmlWindow* window) {
        PrHtmlPage* page = htmlDocumentPage(window->document);
        if (page != nullptr && page->host.rendered != nullptr)
            page->host.rendered(page->host.context, page);
    });
    for (PrHtmlWindow* window : windows)
        domEventTargetRelease(window);
    windows.reset();
}

// Runs the first queued task, if there is one.
bool runQueued(PrHtmlWindow* window) {
    if (window->taskHead == window->tasks.count)
        return false;
    HtmlTask task = window->tasks.data[window->taskHead++];
    if (window->taskHead == window->tasks.count) {
        window->tasks.count = 0;
        window->taskHead = 0;
    }
    window->delayingTasks -= task.delaysLoad ? 1 : 0;
    bool outer = window->runningTask;
    window->runningTask = true;
    task.run(task.data);
    window->runningTask = outer;
    return true;
}

// The queued tasks that run in a row while a timer or an animation frame is due.
constexpr uint32_t kMaxQueuedRun = 16;

// The longest idle period (requestidlecallback/#start-an-idle-period-algorithm), in milliseconds.
constexpr double kIdleMaxPeriod = 50;

// How many idle callbacks in a row, each requesting the next, make a loop that may never end, which the window does not
// wait for (htmlWindowIsIdle). A callback runs in the idle period after its request, so the loop has run for at least
// this many periods by then, while a chain of a few callbacks runs to its end.
constexpr uint32_t kIdleEndlessDepth = 10;

// A request's timeout, which a timer of the window runs.
struct IdleTimeout {
    PrHtmlWindow* window;
    uint32_t handle;
};

// Returns the first time after which the idle period must yield: `deadline`, or a timer of the page's own, or an
// animation frame that the window wants. A request's own timeout does not end an idle period.
PrClockTime idleCap(const PrHtmlWindow* window, PrClockTime deadline);

// Removes the request `handle` from `list` and writes it to `out`. Returns false if the list does not hold it.
bool takeIdleRequest(RawArray<HtmlIdleRequest>* list, uint32_t handle, HtmlIdleRequest* out) {
    for (uint32_t i = 0; i < list->count; ++i) {
        if (list->data[i].handle == handle) {
            *out = list->data[i];
            list->erase(i);
            return true;
        }
    }
    return false;
}

void invokeIdle(PrHtmlWindow* window, const HtmlIdleRequest& request, PrClockTime deadline, bool didTimeout) {
    bool running = window->runningIdle;
    uint32_t depth = window->runningIdleDepth;
    window->runningIdle = true;
    window->runningIdleDepth = request.depth;
    request.callback.invoke(request.callback.context, deadline, didTimeout);
    window->runningIdle = running;
    window->runningIdleDepth = depth;
    release(request.callback);
}

// Runs a request whose timeout passed (requestidlecallback/#invoke-idle-callback-timeout-algorithm).
void idleTimedOut(void* PR_NULLABLE context) {
    IdleTimeout* timeout = static_cast<IdleTimeout*>(context);
    PrHtmlWindow* window = timeout->window;
    HtmlIdleRequest request{};
    if (takeIdleRequest(&window->idleRequests, timeout->handle, &request) ||
            takeIdleRequest(&window->idleRunnable, timeout->handle, &request)) {
        request.timer = 0;
        invokeIdle(window, request, htmlWindowClockNow(window), true);
    }
}

// Returns true if the current idle period has not ended by `now`.
bool periodRuns(const PrHtmlWindow* window, PrClockTime now) {
    return !prClockTimeIsNone(window->idleDeadline) && now < window->idleDeadline;
}

// Returns the time at which an idle callback can run next: now, while the idle period has callbacks left, or else when
// the period ends and the next one starts with the requests made since. A callback that requests another runs it in the
// next period, not in its own (requestidlecallback/#start-an-idle-period-algorithm).
PrClockTime idleDue(const PrHtmlWindow* window, PrClockTime now) {
    return window->idleRunnable.count == 0 && periodRuns(window, now) ? window->idleDeadline : now;
}

// Runs an idle callback, if the event loop has nothing else to do. An idle period starts once the last one has ended,
// and takes the requests made so far. Returns false if no callback ran.
bool runIdle(PrHtmlWindow* window, PrClockTime now) {
    if (window->idleRunnable.count == 0 && window->idleRequests.count == 0)
        return false;
    if (idleDue(window, now) > now)
        return false;
    if (!periodRuns(window, now)) {
        window->idleDeadline = idleCap(window, now + kIdleMaxPeriod);
        for (uint32_t i = 0; i < window->idleRequests.count; ++i)
            window->idleRunnable.push(window->idleRequests.data[i]);
        window->idleRequests.clear();
    }
    if (window->idleRunnable.count == 0 || !periodRuns(window, now))
        return false;
    HtmlIdleRequest request = window->idleRunnable.data[0];
    window->idleRunnable.erase(0);
    if (request.timer != 0)
        htmlWindowClearTimeout(window, request.timer);
    bool outer = window->runningTask;
    window->runningTask = true;
    invokeIdle(window, request, window->idleDeadline, false);
    window->runningTask = outer;
    return true;
}

PrClockTime idleCap(const PrHtmlWindow* window, PrClockTime deadline) {
    for (uint32_t i = 0; i < window->timers.count; ++i) {
        const HtmlTimer& timer = window->timers.data[i];
        if (timer.handler.invoke != idleTimedOut && timer.deadline < deadline)
            deadline = timer.deadline;
    }
    // A frame's window yields to the rendering updates of its top-level window, which render its document.
    const PrHtmlWindow* top = topOf(window);
    if (wantsFrame(top) && frameDue(top) < deadline)
        deadline = frameDue(top);
    return deadline;
}

// Runs at most one task of the window: a queued task, or else the earliest due timer or animation frame, or else an
// idle callback. A task that spins the event loop runs one during its own, and is still running afterward.
bool runNextTask(PrHtmlWindow* window) {
    // A queued task runs first, unless a long run of them has gone by, so that tasks that queue each other do not
    // starve what is due.
    if (window->queuedRun < kMaxQueuedRun && runQueued(window)) {
        ++window->queuedRun;
        return true;
    }
    uint32_t index = nextTimerIndex(window);
    PrClockTime now = htmlWindowClockNow(window);
    bool timer = index != window->timers.count && window->timers.data[index].deadline <= now;
    bool wanted = wantsFrame(window);
    PrClockTime frameAt = wanted ? frameDue(window) : prClockTimeNone();
    bool frame = wanted && frameAt <= now;
    bool outer = window->runningTask;
    window->queuedRun = 0;
    if (frame && (!timer || frameAt <= window->timers.data[index].deadline)) {
        window->runningTask = true;
        runFrame(window, now);
        window->runningTask = outer;
        return true;
    }
    if (!timer) {
        if (runQueued(window)) {
            window->queuedRun = 1;
            return true;
        }
        return runIdle(window, now);
    }

    // Take ownership before invoking, because the callback may cancel or add other timers. An interval that its handler
    // did not clear is set again with the same id (html/#timer-initialisation-steps).
    HtmlTimer fired = window->timers.data[index];
    window->timers.erase(index);
    int32_t runningTimer = window->runningTimer;
    uint32_t runningNesting = window->runningNesting;
    bool runningCleared = window->runningTimerCleared;
    window->runningTimer = fired.id;
    window->runningNesting = fired.nesting;
    window->runningTimerCleared = false;
    window->runningTask = true;
    fired.handler.invoke(fired.handler.context);
    if (fired.interval >= 0 && !window->runningTimerCleared) {
        fired.nesting = fired.nesting + 1;
        int32_t timeout = fired.nesting > 5 && fired.interval < 4 ? 4 : fired.interval;
        fired.deadline = htmlWindowClockNow(window) + double(timeout);
        window->timers.push(fired);
    } else {
        release(fired.handler);
    }
    window->runningTimer = runningTimer;
    window->runningNesting = runningNesting;
    window->runningTimerCleared = runningCleared;
    window->runningTask = outer;
    return true;
}

// Returns the element that a fragment names (html/#find-a-potential-indicated-element): the first element in tree order
// whose ID is the fragment, or else the first a element whose name is the fragment.
PrDomElement* PR_NULLABLE potentialIndicated(PrDomDocument* document, PrStringView fragment) {
    if (PrDomElement* element = domElementById(document, fragment))
        return element;
    for (PrDomNode* node = domNodeNext(document, document); node != nullptr; node = domNodeNext(document, node)) {
        PrDomElement* element = domElementFromNode(node);
        if (element != nullptr && domIsHtml(element, PrDomTag_A) && domAttributeValue(element, "name") == fragment)
            return element;
    }
    return nullptr;
}

// Makes `element` the document's target element, or clears the target if `element` is null, and restyles the elements
// that depend on :target.
void setTarget(PrDomDocument* document, PrDomElement* PR_NULLABLE element) {
    PrDomElement* from = document->target;
    document->target = element;
    CssPseudoClass state = CssPseudoClass_Target;
    if (from != element)
        cssPresentationStateMoved(from, element, &state, 1);
}

// Frees a window once its last reference is released (DomCountedTarget::destroy). Its browsing context no longer names
// it.
void freeWindow(DomCountedTarget* target) {
    PrHtmlWindow* window = static_cast<PrHtmlWindow*>(target);
    if (window->context != nullptr && window->context->window == window)
        window->context->window = nullptr;
    htmlBrowsingContextRelease(window->context);
    domEventTargetRelease(window->creator);
    if (window->document != nullptr && htmlDocumentFormerWindow(window->document) == window)
        htmlDocumentSetFormerWindow(window->document, nullptr);
    domNodeRelease(window->document);
    // A window that ran script cleared its work as it closed, and took none after (htmlWindowClearTasks).
    PR_ASSERT(window->timers.count == 0 && window->frameRequests.count == 0 && window->idleRequests.count == 0);
    window->timers.reset();
    window->tasks.reset();
    window->frameRequests.reset();
    window->frameRunning.reset();
    window->canvases.reset();
    window->mediaElements.reset();
    window->frames.reset();
    htmlRenderBlockingReset(window);
    htmlCustomElementRegistryDestroy(window->customElementRegistry);
    domEventTargetRelease(window->parent);
    prMemoryFree(window);
}

// Returns the window whose document's URL gives the window's document its origin. Two windows with the same source
// share an origin even if it is opaque, whose serialization does not distinguish one from another.
const PrHtmlWindow* originSource(const PrHtmlWindow* window) {
    for (;;) {
        if (htmlWindowHasOwnOpaqueOrigin(window))
            return window;
        // A document at a URL that matches about:blank (html/#matches-about:blank), whose query may be anything,
        // inherits its origin from its creator, or else from its parent. A document at about:srcdoc inherits its
        // parent's.
        const PrUrl* url = window->document->url;
        const PrHtmlWindow* from = nullptr;
        if (prUrlScheme(url) == "about" && prUrlPath(url) == "blank")
            from = window->creator != nullptr ? window->creator : window->parent;
        else if (prUrlScheme(url) == "about" && prUrlPath(url) == "srcdoc" && prUrlQuery(url).data == nullptr)
            from = window->parent;
        if (from == nullptr)
            return window;
        window = from;
    }
}

// Sets the last activation timestamp of the descendants of `window` that have the origin of `origin` to `now`.
void notifyDescendants(PrHtmlWindow* window, const PrHtmlWindow* origin, PrClockTime now) {
    for (uint32_t i = 0; i < window->frames.count; ++i) {
        PrHtmlWindow* frame = window->frames.data[i].window;
        if (htmlWindowIsSameOrigin(frame, origin)) {
            frame->lastActivation = now;
            frame->activationConsumed = false;
        }
        notifyDescendants(frame, origin, now);
    }
}

void consumeActivation(PrHtmlWindow* window) {
    if (!prClockTimeIsNone(window->lastActivation))
        window->activationConsumed = true;
    for (uint32_t i = 0; i < window->frames.count; ++i)
        consumeActivation(window->frames.data[i].window);
}

// Returns true if `ancestor` holds `window` through frames.
bool isAncestor(const PrHtmlWindow* ancestor, const PrHtmlWindow* window) {
    for (const PrHtmlWindow* at = window->parent; at != nullptr; at = at->parent) {
        if (at == ancestor)
            return true;
    }
    return false;
}

} // namespace

int32_t htmlWindowSetTimeout(PrHtmlWindow* window, const PrHtmlTimerHandler* handler, int32_t timeout, bool repeats,
        bool endless) {
    int32_t id;
    do {
        id = window->nextTimerId == INT32_MAX ? 1 : window->nextTimerId + 1;
        window->nextTimerId = id;
    } while (timerIndex(window, id) != window->timers.count || id == window->runningTimer);

    // html/#timer-initialisation-steps: a timer set by a timer's handler is nested one deeper, and one set by a
    // microtask, which a checkpoint runs, is in no timer's task.
    bool inTimer = window->runningTimer != 0 && !window->agent->performingCheckpoint;
    uint32_t nesting = inTimer ? window->runningNesting + 1 : 0;
    timeout = timeout > 0 ? timeout : 0;
    if (nesting > 5 && timeout < 4)
        timeout = 4;
    HtmlTimer timer{*handler, htmlWindowClockNow(window) + double(timeout), id, repeats ? timeout : -1, nesting, endless};
    if (window->workDropped)
        return id;
    if (timer.handler.retain != nullptr)
        timer.handler.retain(timer.handler.context);
    window->timers.push(timer);
    return id;
}

void htmlWindowClearTimeout(PrHtmlWindow* window, int32_t id) {
    // An interval that clears itself while its handler runs is not set again. Zero names no timer.
    if (id != 0 && id == window->runningTimer)
        window->runningTimerCleared = true;
    uint32_t index = id > 0 ? timerIndex(window, id) : window->timers.count;
    if (index == window->timers.count)
        return;
    PrHtmlTimerHandler handler = window->timers.data[index].handler;
    window->timers.erase(index);
    release(handler);
}

void htmlWindowRunAfterTimeout(PrHtmlWindow* window, const PrHtmlTimerHandler* handler, double milliseconds) {
    if (window->workDropped)
        return;
    HtmlTimer timer{
        .handler = *handler,
        .deadline = htmlWindowClockNow(window) + (milliseconds > 0 ? milliseconds : 0),
        .id = 0,
        .interval = -1,
    };
    if (timer.handler.retain != nullptr)
        timer.handler.retain(timer.handler.context);
    window->timers.push(timer);
}

bool htmlWindowRenderBlocked(const PrHtmlWindow* window) {
    // html/#allows-adding-render-blocking-elements holds for an HTML document whose body element is null, and
    // html/#render-blocking-element-set holds the sheets that its parser added there and the elements that block
    // rendering of their own (html_render_blocking.h).
    PrDomDocument* document = window->document;
    if (document == nullptr || document->kind != DomDocumentKind_Html)
        return false;
    return (window->streaming && domDocumentBody(document) == nullptr) || window->renderBlocking.count != 0 ||
        cssDocumentBlocksRendering(document);
}

PrClockTime htmlWindowClockNow(const PrHtmlWindow* window) {
    return prClockNow(window->clock);
}

PrHtmlWindow* htmlWindowCreate(void) {
    PrHtmlWindow* window = allocZeroed<PrHtmlWindow>();
    window->type = DomTargetType_Window;
    window->references = 1;
    window->destroy = freeWindow;
    for (PrHtmlPreference preference = 0; preference < PrHtmlPreference_Count; ++preference) {
        PrHtmlPreferenceObject& object = window->preferences[preference];
        object.type = DomTargetType_Preference;
        object.owner = window;
        object.window = window;
        object.preference = preference;
    }
    window->performance.type = DomTargetType_Performance;
    window->performance.owner = window;
    window->performance.window = window;
    window->orientation.type = DomTargetType_ScreenOrientation;
    window->orientation.owner = window;
    window->orientation.window = window;
    window->orientation.reported = PrHtmlOrientationType_LandscapePrimary;
    return window;
}

void htmlWindowStartClock(PrHtmlWindow* window) {
    window->timeOrigin = htmlWindowClockNow(window);
    window->timeOriginWall = prTimeSystemToUnixMilliseconds(prClockSystemNow(window->clock));
    window->lastFrame = window->timeOrigin;
}

void htmlWindowBackdateClock(PrHtmlWindow* window, PrClockTime origin) {
    window->timeOriginWall -= window->timeOrigin - origin;
    window->timeOrigin = origin;
}

void htmlWindowRevokeObjectUrls(PrHtmlWindow* window) {
    htmlMediaSourceUrlsReset(window);
    PrHtmlPage* page = htmlDocumentPage(window->document);
    PrRawString origin = htmlWindowOrigin(window);
    for (uint32_t i = 0; i < window->objectUrls.count; ++i) {
        PrStringView url = prRawStringView(&window->objectUrls.data[i]);
        if (page != nullptr && page->host.fetcher != nullptr)
            prFetchBlobUrlRevoke(page->host.fetcher, url, prRawStringView(&origin));
        prRawStringReset(&window->objectUrls.data[i]);
    }
    prRawStringReset(&origin);
    window->objectUrls.reset();
}

double htmlWindowNow(const PrHtmlWindow* window) {
    return htmlWindowTimeFromClock(window, htmlWindowClockNow(window));
}

double htmlCoarsen(double milliseconds) {
    return prF64Floor(milliseconds * 10) / 10;
}

double htmlWindowTimeFromClock(const PrHtmlWindow* window, PrClockTime time) {
    return htmlCoarsen(time - window->timeOrigin);
}

double htmlWindowFrameTime(const PrHtmlWindow* window) {
    return htmlWindowTimeFromClock(window, window->lastFrame);
}

bool htmlWindowWantsFrame(const PrHtmlWindow* window) {
    return treeRendersNext(topOf(window));
}

void htmlWindowRunFrame(PrHtmlWindow* window, PrClockTime now) {
    PR_ASSERT(window->parent == nullptr);
    bool outer = window->runningTask;
    window->runningTask = true;
    runFrame(window, now);
    window->runningTask = outer;
}

bool htmlWindowSettled(const PrHtmlWindow* window) {
    return !anyInTree(topOf(window), [](const PrHtmlWindow* w) {
        if (htmlWindowRenderBlocked(w))
            return true;
        PrCssPresentation* presentation = presentationOf(w);
        return w->revealing || awaitsRenderingSteps(w) || (presentation != nullptr &&
            (!cssPresentationIsCurrent(presentation) || changedSinceFrame(w, presentation)));
    });
}

void htmlWindowQueueTask(PrHtmlWindow* window, void (*run)(void* data), void* data,
        void (*PR_NULLABLE drop)(void* data), bool delaysLoad) {
    if (window->workDropped) {
        if (drop != nullptr)
            drop(data);
        return;
    }
    // Tasks that have run are released once they make up at least half of the queue, so that a pop has constant cost.
    if (window->taskHead != 0 && window->taskHead * 2 >= window->tasks.count) {
        window->tasks.erase(0, window->taskHead);
        window->taskHead = 0;
    }
    window->tasks.push(HtmlTask{
        .run = run,
        .data = data,
        .drop = drop,
        .order = window->agent->queuedTasks++,
        .delaysLoad = delaysLoad,
    });
    window->delayingTasks += delaysLoad ? 1 : 0;
}

PrRawString htmlWindowOrigin(const PrHtmlWindow* window) {
    const PrHtmlWindow* source = originSource(window);
    if (htmlWindowHasOwnOpaqueOrigin(source))
        return prRawStringCopy("null");
    return prUrlOrigin(source->document->url);
}

bool htmlWindowHasOwnOpaqueOrigin(const PrHtmlWindow* window) {
    return (window->sandbox & HtmlSandboxFlag_Origin) != 0 || window->inlineContent;
}

HtmlSandboxFlags htmlSandboxParse(PrStringView value) {
    RawArray<PrStringView> tokens;
    domOrderedSetParse(value, &tokens);
    HtmlSandboxFlags allowed = 0;
    for (uint32_t i = 0; i < tokens.count; ++i) {
        for (uint32_t t = 0; t < kHtmlSandboxTokenCount; ++t) {
            if (prAsciiEqualsFold(tokens.data[i], kHtmlSandboxTokens[t]))
                allowed |= kAllowed[t];
        }
    }
    tokens.reset();
    return HtmlSandboxFlag_All & ~allowed;
}

bool htmlWindowAllowedToNavigate(const PrHtmlWindow* source, const PrHtmlWindow* target) {
    HtmlSandboxFlags sandbox = source->sandbox;
    bool top = target->parent == nullptr;
    if (source != target && !isAncestor(source, target) && !top && (sandbox & HtmlSandboxFlag_Navigation) != 0)
        return false;
    if (top && isAncestor(target, source)) {
        bool activated = prHtmlWindowHasTransientActivation(source);
        if (activated && (sandbox & HtmlSandboxFlag_TopLevelNavigationWithActivation) != 0)
            return false;
        if (!activated && (sandbox & HtmlSandboxFlag_TopLevelNavigationWithoutActivation) != 0)
            return false;
    }
    // A sandboxed document may navigate a top-level traversable other than its own only if it is that traversable's one
    // permitted sandboxed navigator, which it is for a traversable that it opened.
    if (top && source != target && !isAncestor(target, source) && (sandbox & HtmlSandboxFlag_Navigation) != 0 &&
            target->context->permittedNavigator != source->context)
        return false;
    // The engine adds a rule that the spec does not have: a cross-origin frame may navigate its top-level traversable
    // only after the user has activated it, or if its sandbox grants allow-top-navigation. This stops an embedded
    // document from taking the page away from the user. A refusal throws, as a refusal by the sandbox does
    // (html/#navigate).
    bool granted = sandbox != 0 && (sandbox & HtmlSandboxFlag_TopLevelNavigationWithoutActivation) == 0;
    if (top && isAncestor(target, source) && !granted && !htmlWindowIsSameOrigin(source, target) &&
            !prHtmlWindowHasStickyActivation(source))
        return false;
    return true;
}

bool htmlWindowIsSameOriginDomain(const PrHtmlWindow* a, const PrHtmlWindow* b) {
    const PrHtmlWindow* sourceA = originSource(a);
    const PrHtmlWindow* sourceB = originSource(b);
    if (sourceA == sourceB)
        return true;
    bool domainA = !prRawStringIsNull(&sourceA->domain);
    bool domainB = !prRawStringIsNull(&sourceB->domain);
    if (!domainA && !domainB)
        return htmlWindowIsSameOrigin(a, b);
    if (!domainA || !domainB || htmlWindowEffectiveDomain(a).data == nullptr || htmlWindowEffectiveDomain(b).data == nullptr)
        return false;
    return prUrlScheme(sourceA->document->url) == prUrlScheme(sourceB->document->url) &&
        prRawStringView(&sourceA->domain) == prRawStringView(&sourceB->domain);
}

PrStringView htmlWindowEffectiveDomain(const PrHtmlWindow* window) {
    const PrHtmlWindow* source = originSource(window);
    if (htmlWindowHasOwnOpaqueOrigin(source))
        return PrStringView{};
    if (!prRawStringIsNull(&source->domain))
        return prRawStringView(&source->domain);
    PrStringView host = prUrlHost(source->document->url);
    return host.size != 0 ? host : PrStringView{};
}

void htmlWindowSetDomain(PrHtmlWindow* window, PrStringView domain) {
    PrHtmlWindow* source = const_cast<PrHtmlWindow*>(originSource(window));
    prRawStringReplace(&source->domain, domain);
}

bool htmlWindowIsSameOrigin(const PrHtmlWindow* a, const PrHtmlWindow* b) {
    const PrHtmlWindow* sourceA = originSource(a);
    const PrHtmlWindow* sourceB = originSource(b);
    if (sourceA == sourceB)
        return true;
    // A file: URL's origin is the implementation's to define (url/#concept-url-origin). The documents of file: URLs
    // share one, unless a sandbox gives one an opaque origin of its own, as they share one storage area.
    if (prUrlScheme(sourceA->document->url) == "file" && prUrlScheme(sourceB->document->url) == "file")
        return !htmlWindowHasOwnOpaqueOrigin(sourceA) && !htmlWindowHasOwnOpaqueOrigin(sourceB);
    PrRawString originA = htmlWindowOrigin(a);
    PrRawString originB = htmlWindowOrigin(b);
    bool same = htmlOriginIsSame(prRawStringView(&originA), prRawStringView(&originB));
    prRawStringReset(&originA);
    prRawStringReset(&originB);
    return same;
}

bool htmlWindowIsSameOriginAsUrl(const PrHtmlWindow* window, const PrUrl* url) {
    const PrHtmlWindow* source = originSource(window);
    // The documents of file: URLs share the origin of every file: URL, as they share one with each other.
    if (prUrlScheme(source->document->url) == "file" && prUrlScheme(url) == "file")
        return !htmlWindowHasOwnOpaqueOrigin(source);
    PrRawString origin = htmlWindowOrigin(window);
    PrRawString other = prUrlOrigin(url);
    bool same = htmlOriginIsSame(prRawStringView(&origin), prRawStringView(&other));
    prRawStringReset(&origin);
    prRawStringReset(&other);
    return same;
}

void htmlWindowNotifyDescendants(PrHtmlWindow* window, PrClockTime now) {
    notifyDescendants(window, window, now);
}

void htmlWindowConsumeActivation(PrHtmlWindow* window) {
    PrHtmlWindow* top = window;
    while (top->parent != nullptr)
        top = top->parent;
    consumeActivation(top);
}

uint32_t htmlWindowRequestIdleCallback(PrHtmlWindow* window, const PrHtmlIdleRequestCallback* callback, uint32_t timeout) {
    uint32_t handle = ++window->nextIdleHandle;
    if (window->workDropped)
        return handle;
    if (callback->retain != nullptr)
        callback->retain(callback->context);
    uint32_t depth = window->runningIdle ? window->runningIdleDepth + 1 : 0;
    HtmlIdleRequest request{
        .callback = *callback,
        .handle = handle,
        .timer = 0,
        .depth = depth,
        .endless = depth >= kIdleEndlessDepth,
    };
    if (timeout > 0) {
        IdleTimeout* context = allocZeroed<IdleTimeout>();
        *context = IdleTimeout{window, handle};
        PrHtmlTimerHandler handler{
            .invoke = idleTimedOut,
            .context = context,
            .retain = nullptr,
            .release = [](void* PR_NULLABLE data) { prMemoryFree(data); },
        };
        int32_t clamped = timeout > 0x7fffffffu ? 0x7fffffff : int32_t(timeout);
        request.timer = htmlWindowSetTimeout(window, &handler, clamped, false, true);
    }
    window->idleRequests.push(request);
    return handle;
}

void htmlWindowCancelIdleCallback(PrHtmlWindow* window, uint32_t handle) {
    HtmlIdleRequest request{};
    if (!takeIdleRequest(&window->idleRequests, handle, &request) && !takeIdleRequest(&window->idleRunnable, handle, &request))
        return;
    if (request.timer != 0)
        htmlWindowClearTimeout(window, request.timer);
    release(request.callback);
}

double htmlWindowIdleTimeRemaining(const PrHtmlWindow* window, PrClockTime deadline) {
    PrClockTime now = htmlWindowClockNow(window);
    double remaining = idleCap(window, deadline) - now;
    // The time to the next frame is also measured from the last frame, which is no later than now. A frame's time
    // rounds by its magnitude, which can put it past its intervals from now, and the time left never exceeds them.
    const PrHtmlWindow* top = topOf(window);
    if (wantsFrame(top)) {
        double toFrame = (top->lastFrame - now) + framesToDue(top) * kHtmlFrameInterval;
        remaining = toFrame < remaining ? toFrame : remaining;
    }
    // The time left is coarsened as the window's times are, which also drops what the sum of a period's start, or of a
    // timer's, and its length leaves past the length as it rounds.
    return remaining > 0 ? htmlCoarsen(remaining) : 0;
}

uint32_t htmlWindowRequestAnimationFrame(PrHtmlWindow* window, const PrHtmlFrameRequestCallback* callback) {
    uint32_t handle = ++window->nextFrameHandle;
    if (window->workDropped)
        return handle;
    if (callback->retain != nullptr)
        callback->retain(callback->context);
    window->frameRequests.push(HtmlFrameRequest{*callback, handle});
    return handle;
}

void htmlWindowCancelAnimationFrame(PrHtmlWindow* window, uint32_t handle) {
    for (uint32_t i = 0; i < window->frameRunning.count; ++i) {
        HtmlFrameRequest* request = &window->frameRunning.data[i];
        if (request->handle == handle && request->callback.invoke != nullptr) {
            release(request->callback);
            request->callback.invoke = nullptr;
            return;
        }
    }
    for (uint32_t i = 0; i < window->frameRequests.count; ++i) {
        HtmlFrameRequest* request = &window->frameRequests.data[i];
        if (request->handle != handle)
            continue;
        release(request->callback);
        window->frameRequests.erase(i);
        return;
    }
}

void htmlWindowClearTasks(PrHtmlWindow* window) {
    window->workDropped = true;
    for (uint32_t i = window->taskHead; i < window->tasks.count; ++i) {
        if (window->tasks.data[i].drop != nullptr)
            window->tasks.data[i].drop(window->tasks.data[i].data);
    }
    window->tasks.reset();
    window->taskHead = 0;
    window->delayingTasks = 0;
    for (uint32_t i = 0; i < window->frameRequests.count; ++i)
        release(window->frameRequests.data[i].callback);
    window->frameRequests.reset();
    for (uint32_t i = 0; i < window->idleRequests.count; ++i)
        release(window->idleRequests.data[i].callback);
    for (uint32_t i = 0; i < window->idleRunnable.count; ++i)
        release(window->idleRunnable.data[i].callback);
    window->idleRequests.reset();
    window->idleRunnable.reset();
    while (window->timers.count != 0) {
        PrHtmlTimerHandler handler = window->timers.last().handler;
        window->timers.erase(window->timers.count - 1);
        release(handler);
    }
    window->timers.reset();
}

bool htmlWindowIsIdle(const PrHtmlWindow* window) {
    for (uint32_t i = 0; i < window->timers.count; ++i) {
        // An interval, like an endless timer, runs until something ends it, which may never happen.
        if (!window->timers.data[i].endless && window->timers.data[i].interval < 0)
            return false;
    }
    for (uint32_t i = 0; i < window->idleRequests.count; ++i) {
        if (!window->idleRequests.data[i].endless)
            return false;
    }
    for (uint32_t i = 0; i < window->idleRunnable.count; ++i) {
        if (!window->idleRunnable.data[i].endless)
            return false;
    }
    PrCssPresentation* presentation = presentationOf(window);
    return window->taskHead == window->tasks.count && window->frameRequests.count == 0 && !window->revealing &&
        !awaitsRenderingSteps(window) && !htmlMediaAwaitsPicture(window) &&
        (presentation == nullptr || (!cssPresentationHasWork(presentation) &&
            !changedSinceFrame(window, presentation) && !cssAnimateHaveEventsAhead(presentation->document)));
}

bool htmlWindowIsFullyActive(const PrHtmlWindow* window) {
    for (const PrHtmlWindow* child = window; child->parent != nullptr; child = child->parent) {
        bool held = false;
        for (uint32_t i = 0; i < child->parent->frames.count; ++i)
            held = held || child->parent->frames.data[i].window == child;
        if (!held)
            return false;
    }
    return window->document != nullptr && htmlDocumentPage(window->document) != nullptr;
}

double htmlWindowNextTaskDelay(const PrHtmlWindow* window) {
    if (window->taskHead != window->tasks.count)
        return 0;
    PrClockTime now = htmlWindowClockNow(window);
    bool idle = window->idleRequests.count != 0 || window->idleRunnable.count != 0;
    PrClockTime idleAt = idle ? idleDue(window, now) : prClockTimeNone();
    if (idle && idleAt <= now)
        return 0;
    uint32_t index = nextTimerIndex(window);
    bool frame = wantsFrame(window);
    if (index == window->timers.count && !frame && !idle)
        return -1;
    // The soonest of the next idle period, timer and frame, of those that there are.
    PrClockTime due = idleAt;
    if (index != window->timers.count)
        due = prClockTimeEarliest(due, window->timers.data[index].deadline);
    if (frame)
        due = prClockTimeEarliest(due, frameDue(window));
    double delay = due - now;
    return delay > 0 ? delay : 0;
}

uint64_t htmlWindowFirstTaskOrder(const PrHtmlWindow* window) {
    return window->taskHead != window->tasks.count ? window->tasks.data[window->taskHead].order : kDomTaskOrderNone;
}

bool htmlWindowRunTask(PrHtmlWindow* window) {
    return !window->runningTask && htmlWindowSpinTask(window);
}

bool htmlWindowSpinTask(PrHtmlWindow* window) {
    // A task may replace the window's document, and with it the window, which the page then releases. The window lives
    // until the task returns.
    domEventTargetRetain(window);
    bool ran = runNextTask(window);
    domEventTargetRelease(window);
    return ran;
}

void htmlWindowRunLoadDelaying(PrHtmlWindow* window) {
    while (window->delayingTasks != 0 && !window->runningTask && runQueued(window)) {
    }
}

PrHtmlWindow* PR_NULLABLE htmlFrameWindow(const PrDomElement* container) {
    PrHtmlWindow* window = static_cast<PrHtmlWindow*>(container->document->global);
    for (uint32_t i = 0; window != nullptr && i < window->frames.count; ++i) {
        if (window->frames.data[i].container == container)
            return window->frames.data[i].window;
    }
    return nullptr;
}

PrDomElement* PR_NULLABLE htmlFrameContainer(const PrDomDocument* document) {
    const PrDomEventTarget* global = document->global;
    if (global == nullptr || global->type != DomTargetType_Window)
        return nullptr;
    const PrHtmlWindow* window = static_cast<const PrHtmlWindow*>(global);
    if (window->parent == nullptr || window->document != document)
        return nullptr;
    for (uint32_t i = 0; i < window->parent->frames.count; ++i) {
        const HtmlFrame& frame = window->parent->frames.data[i];
        if (frame.window == window)
            return frame.container;
    }
    return nullptr;
}

PrHtmlWindow* htmlTopWindow(PrHtmlWindow* window) {
    PrHtmlWindow* top = window;
    while (top->parent != nullptr)
        top = top->parent;
    return top;
}

const PrHtmlWindow* htmlTopWindow(const PrHtmlWindow* window) {
    return htmlTopWindow(const_cast<PrHtmlWindow*>(window));
}

PrHtmlWindow* PR_NULLABLE htmlWindowFrameInTreeOrder(const PrHtmlWindow* window, uint32_t index) {
    if (index >= window->frames.count)
        return nullptr;
    // The frame at `index` has that many frames before it.
    for (uint32_t i = 0; i < window->frames.count; ++i) {
        PrDomNode* node = prDomElementAsNode(window->frames.data[i].container);
        uint32_t before = 0;
        for (uint32_t k = 0; k < window->frames.count; ++k) {
            PrDomNode* other = prDomElementAsNode(window->frames.data[k].container);
            if (k != i && (prDomNodeCompareDocumentPosition(node, other) & PrDomNodePosition_Preceding) != 0)
                ++before;
        }
        if (before == index)
            return window->frames.data[i].window;
    }
    return nullptr;
}

PrDomElement* PR_NULLABLE htmlWindowNamedObject(PrHtmlWindow* window, PrStringView name) {
    if (name.size == 0)
        return nullptr;
    PrDomDocument* document = window->document;
    for (PrDomNode* node = domNodeNext(document, document); node != nullptr; node = domNodeNext(document, node)) {
        PrDomElement* element = domElementFromNode(node);
        if (element == nullptr)
            continue;
        if (domElementId(element) == name)
            return element;
        if (element->space != PrDomNamespace_Html)
            continue;
        switch (element->tag) {
            case PrDomTag_Embed:
            case PrDomTag_Form:
            case PrDomTag_Img:
            case PrDomTag_Object: {
                const PrDomAttr* attribute = domAttribute(element, PrDomNamespace_None, "name");
                if (attribute != nullptr && prRawStringView(&attribute->value) == name)
                    return element;
                break;
            }
            default:
                break;
        }
    }
    return nullptr;
}

PrDomElement* PR_NULLABLE htmlIndicatedElement(PrDomDocument* document, PrStringView fragment, bool* top) {
    PrDomElement* indicated = fragment.size != 0 ? potentialIndicated(document, fragment) : nullptr;
    *top = fragment.size == 0;
    if (indicated == nullptr && !*top) {
        PrTextBuffer decoded{};
        prTextBufferReserve(&decoded, fragment.size);
        decoded.size = uint32_t(prUrlPercentDecode(fragment, decoded.data, fragment.size));
        indicated = potentialIndicated(document, prTextBufferView(&decoded));
        *top = indicated == nullptr && prAsciiEqualsFold(prTextBufferView(&decoded), "top");
        prTextBufferReset(&decoded);
    }
    return indicated;
}

void htmlWindowScrollToFragment(PrHtmlWindow* window) {
    PrDomDocument* document = window->document;
    PrStringView written = prUrlFragment(document->url);
    if (written.data == nullptr) {
        setTarget(document, nullptr);
        return;
    }
    // The indicated part (html/#select-the-indicated-part) is an element that the fragment names, as written or
    // decoded, or the top of the document for an empty fragment or "top". A PDF viewer's document scrolls to the page
    // that the fragment names (RFC 8118).
    if (htmlPdfScrollToFragment(window, written)) {
        setTarget(document, nullptr);
        return;
    }
    bool top = false;
    PrDomElement* indicated = htmlIndicatedElement(document, written, &top);
    setTarget(document, indicated);
    if (indicated != nullptr) {
        PrCssScrollIntoViewOptions options = prCssScrollIntoViewOptionsDefault();
        prCssElementScrollIntoView(indicated, &options);
        htmlFocusFragment(indicated);
    } else if (top) {
        cssViewScrollViewport(document, PrLayoutScrollVec{}, PrCssScrollBehavior_Auto);
    }
}

PrStatus htmlWindowNavigate(PrHtmlWindow* window, PrHtmlWindow* source, PrUrl* url, PrHtmlHistoryHandling handling,
        PrFetchReferrerPolicy referrerPolicy, const HtmlPostResource* post) {
    // html/#navigate: a source that sandboxing does not allow to navigate the window navigates nowhere.
    if (!htmlWindowAllowedToNavigate(source, window)) {
        prUrlDestroy(url);
        return PrStatus_NotAllowed;
    }
    PrDomDocument* document = window->document;
    PrRawString before = prUrlSerialize(document->url, PrUrlSerialization_ExcludeFragment);
    PrRawString after = prUrlSerialize(url, PrUrlSerialization_ExcludeFragment);
    bool fragment = post == nullptr && prRawStringView(&before) == prRawStringView(&after) && prUrlFragment(url).data != nullptr;
    prRawStringReset(&before);
    prRawStringReset(&after);
    if (!fragment) {
        PrRawString href = prUrlSerialize(url, PrUrlSerialization_Whole);
        prUrlDestroy(url);
        HtmlHistoryCommit commit =
            handling == PrHtmlHistoryHandling_Replace ? HtmlHistoryCommit_Replace : HtmlHistoryCommit_Push;
        // html/#navigate: a navigation that the source is not allowed to make throws.
        if (!htmlWindowAllowedToNavigate(source, window)) {
            prRawStringReset(&href);
            return PrStatus_NotAllowed;
        }
        bool navigated = htmlPageNavigate(window, source, prRawStringView(&href), commit, 0, referrerPolicy, post);
        prRawStringReset(&href);
        return navigated ? PrStatus_Ok : PrStatus_NotSupported;
    }
    // html/#navigate-fragid: the URL that the document has already replaces its entry (html/#navigate), popstate fires,
    // hashchange follows if the fragment changed, and the document scrolls to the fragment.
    PrRawString old = prUrlSerialize(document->url, PrUrlSerialization_Whole);
    PrRawString next = prUrlSerialize(url, PrUrlSerialization_Whole);
    if (prRawStringView(&old) == prRawStringView(&next))
        handling = PrHtmlHistoryHandling_Replace;
    prRawStringReset(&next);
    prUrlDestroy(document->url);
    document->url = url;
    htmlHistoryUpdate(window, prRawStringNull(), handling);
    htmlHistoryNotify(window, prRawStringView(&old));
    prRawStringReset(&old);
    htmlWindowScrollToFragment(window);
    return PrStatus_Ok;
}

PrStringView htmlElementTarget(const PrDomElement* element, PrStringView target) {
    const PrDomDocument* document = element->document;
    if (target.data == nullptr)
        target = domAttributeValue(element, "target");
    if (target.data == nullptr && document->baseElements != 0) {
        const PrDomNode* node = domNodeNext(document, document);
        while (target.data == nullptr && node != nullptr) {
            const PrDomElement* base = domElementFromNode(node);
            if (base != nullptr && domIsHtml(base, PrDomTag_Base))
                target = domAttributeValue(base, "target");
            node = domNodeNext(document, node);
        }
    }
    bool hasBreak = false;
    bool hasLess = false;
    for (size_t i = 0; i < target.size; ++i) {
        hasBreak = hasBreak || target.data[i] == '\t' || target.data[i] == '\n' || target.data[i] == '\r';
        hasLess = hasLess || target.data[i] == '<';
    }
    return hasBreak && hasLess ? PrStringView{"_blank"} : target;
}

bool htmlElementNoopener(const PrDomElement* element, PrStringView target) {
    return htmlRelHolds(element, "noopener") || htmlRelHolds(element, "noreferrer") ||
        (!htmlRelHolds(element, "opener") && prAsciiEqualsFold(target, "_blank"));
}

void htmlWindowFollowHyperlink(PrHtmlWindow* window, PrDomElement* element) {
    PrDomDocument* document = window->document;
    PrStringView href = domElementLinkHref(element);
    if (element->document != document || !domIsConnected(element) || href.data == nullptr)
        return;
    PrUrl* url = nullptr;
    PrStatus status = domDocumentParseUrl(document, href, &url);
    if (status != PrStatus_Ok)
        return;
    uint8_t referrerPolicy = PrFetchReferrerPolicy_Default;
    if (htmlRelHolds(element, "noreferrer"))
        referrerPolicy = PrFetchReferrerPolicy_NoReferrer;
    else
        domReferrerPolicyFromToken(domAttributeValue(element, "referrerpolicy"), &referrerPolicy);
    PrStringView target = htmlElementTarget(element);
    bool noopener = htmlElementNoopener(element, target);
    PrRawString serialized = prUrlSerialize(url, PrUrlSerialization_Whole);
    HtmlOpenFlags flags = noopener ? HtmlOpenFlag_NoOpener : 0;
    HtmlChosenNavigable chosen = htmlPageChooseNavigable(window, target, flags, prRawStringView(&serialized));
    prRawStringReset(&serialized);
    if (chosen.window == nullptr || !htmlWindowIsFullyActive(chosen.window)) {
        prUrlDestroy(url);
        return;
    }
    // A new context navigates in place of its initial about:blank.
    PrHtmlHistoryHandling handling = PrHtmlHistoryHandling_Push;
    if (chosen.type != HtmlWindowType_ExistingOrNone)
        handling = PrHtmlHistoryHandling_Replace;
    htmlWindowNavigate(chosen.window, window, url, handling, referrerPolicy);
}

} // namespace pr_impl
