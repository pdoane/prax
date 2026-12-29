// The browser's window: the chrome and the active tab's page presented together, and the window's input routed to them.
//
// A frame builds the chrome, whose frame commits its scene to the window's compositor, posts the frame to the active
// tab's view at the extent of the page's box, and presents the compositor: the chrome's scene, with the active tab's
// page in the page's box, rendered in one pass. A frame that would show what the window shows renders nothing, and the
// window keeps its pixels.

#include "apps/browser/browser.h"

#include "pr/alloc.h"
#include "pr/draw_cpu.h"
#include "pr/draw_glyph_bitmap.h"
#include "pr/draw_glyph_svg.h"
#include "pr/draw_renderer_backend.h"
#include "pr/draw_select.h"
#include "pr/float.h"
#include "pr/gpu_select.h"
#include "pr/kit_theme.h"
#include "pr/layout_query.h"
#include "pr/layout_tree.h"
#include "pr/layout_unit.h"
#include "pr/min_max.h"
#include "pr/perf.h"
#include "pr/print.h"
#include "pr/status.h"
#include "pr/string.h"
#include "pr/time.h"

#include "apps/browser/chrome.h"
#include "apps/browser/commands.h"
#include "apps/browser/semantics.h"
#include "apps/browser/tab.h"

namespace browser {

using namespace pr;

namespace {

// The color that the page's box shows before its page has a frame to present.
constexpr PrColor16 kBlankCanvas = PR_COLOR16(1, 1, 1, 1);

// How early a frame may run before the time that an output asked for it at, in milliseconds, and still be the frame
// that it asked for. The window runs that frame at the display's refresh at or after the time.
constexpr double kDueSlack = 2;

// The frame time over which the statistics' sums run before they become figures, in milliseconds.
constexpr double kStatsPeriod = 1000;

void build(void* context, PrUi*, const PrUiRound*) {
    chromeBuild(*static_cast<Browser*>(context));
}

// ---------------------------------------------------------------------------------------------------------------------
// Presenting

// Makes the frames' statistics into the figures that the panel and --stats show, once a second of frame time has passed
// since the last figures, prints them under --stats, and starts counting again. `now` is the frame's time, and the
// frame itself counts toward the next figures. The frame that the panel's refresh asks for a second after the last
// figures may run up to kDueSlack early, and makes the figures.
void figureStats(Browser& b, PrClockTime now) {
    if (prClockTimeIsNone(b.statsSince)) {
        b.statsSince = now;
        b.statsCursor = prPerfCursor();
    }
    double elapsed = now - b.statsSince;
    if (elapsed + kDueSlack < kStatsPeriod)
        return;
    auto per = [](double total, uint32_t count) { return count != 0 ? total / double(count) : 0; };
    double gpu = double(b.statsGpu.exchange(0)) / 1000;
    uint32_t timed = b.statsTimed.exchange(0);
    PrDrawGpuTimes prepare{.untimed = b.statsUntimed.exchange(0)};
    for (uint32_t c = 0; c < PrDrawSurfaceCause_Count; ++c)
        prepare.surfaces[c] = per(double(b.statsPrepare[c].exchange(0)) / 1000, timed);
    prepare.data = per(double(b.statsPrepare[PrDrawSurfaceCause_Count].exchange(0)) / 1000, timed);
    // A kind of work that ran once stays in the figures, with no count, so that the panel's rows keep their places.
    for (const WorkFigure& was : b.statsShown.work) {
        bool found = false;
        for (const WorkFigure& w : b.statsWork)
            found = found || w.name == was.name;
        if (!found)
            b.statsWork.push(WorkFigure{.name = was.name});
    }
    FrameFigures& shown = b.statsShown;
    shown = FrameFigures{
        .handled = b.framesHandled,
        .rendered = b.framesRendered,
        .averages = {
            .framesPerSecond = double(b.statsRendered) * 1000 / elapsed,
            .cpu = per(b.statsCpu, b.statsRendered),
            .wait = per(b.statsWait, b.statsRendered),
            .submit = per(b.statsSubmit, b.statsRendered),
            .gpu = per(gpu, b.statsRendered),
            .skipped = per(b.statsSkippedCpu, b.statsSkipped),
            .events = per(b.statsEvents, b.statsEventCount),
            .prepare = prepare,
        },
        .longestFrame = b.statsLongestFrame,
        .longestEvent = b.statsLongestEvent,
        .timed = timed,
        .skipped = b.statsSkipped,
        .draw = b.statsLast,
        .pixels = b.statsPixels,
        .work = move(b.statsWork),
    };
    b.statsWork = {};
    for (uint32_t c = 0; c < FrameCause_Count; ++c) {
        shown.causes[c] = b.statsCauses[c];
        b.statsCauses[c] = 0;
    }
    if (b.stats)
        printError("browser: {}\n", statsLine(statsParts(shown)));
    b.statsSince = now;
    b.statsFrames = 0;
    b.statsRendered = 0;
    b.statsSkipped = 0;
    b.statsOwn = 0;
    b.statsEventCount = 0;
    b.statsCpu = 0;
    b.statsWait = 0;
    b.statsSubmit = 0;
    b.statsLongestFrame = 0;
    b.statsSkippedCpu = 0;
    b.statsEvents = 0;
    b.statsLongestEvent = 0;
}

// Adds the work that the threads' profiling recorded since the last read to the statistics, by the scopes' names.
void readWork(Browser& b) {
    prPerfRead(&b.statsCursor, [](const PrPerfScope* scope, void* PR_NULLABLE context) {
        Array<WorkFigure>& work = *static_cast<Array<WorkFigure>*>(context);
        PrStringView name = scope->site->name;
        WorkFigure* figure = nullptr;
        for (WorkFigure& w : work) {
            if (w.name == name)
                figure = &w;
        }
        if (figure == nullptr) {
            work.push(WorkFigure{.name = name});
            figure = &work[work.count() - 1];
        }
        double took = prPerfMilliseconds(scope->end - scope->begin);
        ++figure->count;
        figure->total += took;
        figure->longest = took > figure->longest ? took : figure->longest;
    }, &b.statsWork);
}

// Counts the frame under the causes that asked for it, and as skipped if it rendered nothing because it would show what
// the window shows.
void countFrame(Browser& b) {
    ++b.framesHandled;
    ++b.statsFrames;
    for (uint32_t c = 0; c < FrameCause_Count; ++c)
        b.statsCauses[c] += (b.frameCauses & frameCauseBit(FrameCause(c))) != 0 ? 1 : 0;
    b.statsSkipped += b.frameSkipped ? 1 : 0;
    b.statsOwn += b.frameCauses == frameCauseBit(FrameCause_Statistics) ? 1 : 0;
}

// Adds a frame's time on the GPU to the statistics. Called on the device's thread.
void gpuDone(void* PR_NULLABLE context, PrGpuOutcome, double seconds) {
    static_cast<Browser*>(context)->statsGpu.fetchAdd(uint64_t(seconds * 1e6));
}

// Adds the GPU's time on a frame's prepare to the statistics. Called on the device's thread.
void gpuTimes(void* PR_NULLABLE context, const PrDrawGpuTimes* PR_NULLABLE times) {
    if (times == nullptr)
        return;
    Browser& b = *static_cast<Browser*>(context);
    for (uint32_t c = 0; c < PrDrawSurfaceCause_Count; ++c)
        b.statsPrepare[c].fetchAdd(uint64_t(times->surfaces[c] * 1e3));
    b.statsPrepare[PrDrawSurfaceCause_Count].fetchAdd(uint64_t(times->data * 1e3));
    b.statsUntimed.fetchAdd(times->untimed);
    b.statsTimed.fetchAdd(1);
}

// Renders a frame of the window and presents it: the compositor's play over the whole window, if there is one, cleared
// to the canvas color of the chrome's scene. The pass clears to `canvas`, in straight alpha, so the play draws no
// canvas fill. Adds the frame's time on the GPU to the statistics while the window collects them.
void render(Browser& b, const PrDrawPlay* PR_NULLABLE play, PrColor16 canvas) {
    PrDrawDisplayPresentDesc present{.play = play, .extent = b.extent, .clear = canvas, .display = b.shownOn.color};
    if (browserCollectsStats(b)) {
        present.done = gpuDone;
        present.doneContext = &b;
        present.times = gpuTimes;
        present.timesContext = &b;
    }
    PrStatus presented = prDrawDisplayPresenterPresent(b.presenter, &present);
    b.framePending = presented == PrStatus_Pending;
    if (presented != PrStatus_Ok)
        return;
    // Ends the cache's frame. The trim may evict a texture that no frame drew since the previous trim and that nothing
    // else holds.
    prTextureCacheTrim(b.textures);
    b.frameRendered = true;
    ++b.framesRendered;
    ++b.statsRendered;
    b.statsLast = prDrawDisplayPresenterStats(b.presenter);
    b.statsPixels = uint64_t(b.extent.x) * b.extent.y;
}

// ---------------------------------------------------------------------------------------------------------------------
// Input

// Returns true if the pointer at `position` is over the page: in the page's box, with nothing of the chrome over it,
// such as a menu.
bool overPage(Browser& b, PrVec2 position) {
    const PrRect& page = b.chrome.page;
    if (b.chrome.slot == kPrLayoutNodeNone || position.x < page.left || position.x >= page.right ||
            position.y < page.top || position.y >= page.bottom)
        return false;
    PrLayoutNode top = kPrLayoutNodeNone;
    prLayoutTreeHitTest(b.tree, prLayoutVecFromPx(position), &top, 1);
    return top == b.chrome.slot;
}

// Returns the event as the tab's page sees it: its position in the page's viewport, and a scroll's delta in the page's
// CSS pixels, at the tab's zoom.
PrAppEvent toPage(const Browser& b, const Tab& tab, const PrAppEvent& e) {
    return prAppEventPlaced(&e, PrVec2{b.chrome.page.left, b.chrome.page.top}, tab.zoom);
}

// Returns true while the keyboard goes to the page: the active tab shows a page, and nothing of the chrome has focus.
bool pageHasKeys(Browser& b) {
    return b.chrome.slot != kPrLayoutNodeNone && prUiIsFocused(b.ui, kPrLayoutNodeNone);
}

// ---------------------------------------------------------------------------------------------------------------------
// The window

// Opens the tabs and starts the thread that runs them. The tabs' pages draw on the device.
void openTabs(Browser& b) {
    for (const String& address : b.addresses)
        tabOpen(b, address, b.tabs.count());
    if (b.tabs.isEmpty()) {
        tabOpen(b, PrStringView{}, 0);
        b.chrome.focusAddress = true;
    }
    tabActivate(b, *tabAt(b, 0));
    prThreadStart(&b.thread, [](void* PR_NULLABLE context) { tabsRun(*static_cast<Browser*>(context)); }, &b);
    b.started = true;
}

// Returns true if the window can render. Once the device is ready, creates the texture cache, the glyph decoder, the
// renderer, the display shader and the presenter, gives the UI context the renderer that the chrome's portal windows
// present with, and opens the tabs. The pages hold the device, so a lost device stops the browser, and so does a failed
// creation.
bool openDevice(Browser& b) {
    if (b.device == nullptr) {
        printError("browser: no GPU device to render with\n");
        prAppExit(b.app, 1);
        return false;
    }
    if (!prGpuDeviceIsReady(b.device))
        return false;
    if (prGpuDeviceIsLost(b.device)) {
        printError("browser: no GPU device to render with ({})\n", prStatusName(prGpuDeviceLostStatus(b.device)));
        prAppExit(b.app, 1);
        return false;
    }
    if (b.presenter != nullptr)
        return true;
    // If an image arrives after a frame drew without it, the cache requests a frame that draws it.
    PrTextureCacheDesc textures = prTextureCacheDescDefault(b.device);
    textures.tasks = b.pool;
    textures.arrived = [](void* PR_NULLABLE context) {
        browserWantFrame(*static_cast<Browser*>(context), frameCauseBit(FrameCause_Image));
    };
    textures.arrivedContext = &b;
    b.textures = prTextureCacheCreate(&textures);
    prKitSetTextures(b.kit, b.textures);
    // The pages' fonts may have SVG and bitmap glyphs, such as emoji, which the glyph decoder and the image codecs
    // draw.
    PrDrawGlyphDecoder* decoders[] = {
        prDrawGlyphSvgCreate(b.compress, b.textures),
        prDrawGlyphBitmapCreate(b.images, b.textures),
    };
    b.glyphs = prDrawGlyphDecoderSetCreate(decoders, 2);
    PrDrawRendererOptions rendererOptions = prDrawRendererOptionsDefault();
    rendererOptions.glyphDecoders = b.glyphs;
    bool created = prDrawRendererCreateForDevice(b.device, &rendererOptions, &b.renderer) == PrStatus_Ok;
    created = created && prDrawRendererCreateForDevice(b.device, nullptr, &b.content) == PrStatus_Ok;
    b.memory = created ? prGpuDeviceCreate(PrGpuBackend_Memory, nullptr) : nullptr;
    if (b.memory != nullptr) {
        PrTextureCacheDesc memoryTextures = prTextureCacheDescDefault(b.memory);
        b.rasterizerTextures = prTextureCacheCreate(&memoryTextures);
        // The rasterizer draws its bands on the threads that share the pages' work, which outlive it.
        PrDrawExecutor* cpu = nullptr;
        PrDrawCpuOptions threads{.pool = b.workers};
        if (prDrawCpuCreate(b.memory, &threads, &cpu) == PrStatus_Ok)
            prDrawRendererCreate(cpu, nullptr, &b.rasterizer);
    }
    if (created) {
        b.display = prDrawDisplayCreate(b.device);
        // A swap chain that holds more than 8-bit sRGB renders through the display shader.
        PrDrawDisplayPresenterDesc desc{
            .renderer = b.renderer,
            .display = b.display,
            .surface = prAppWindowSurface(b.window),
            .swapChain = {.intent = PrGpuSwapChainIntent_Hdr},
            .clock = b.clock,
        };
        created = prDrawDisplayPresenterCreate(&desc, &b.presenter) == PrStatus_Ok;
    }
    if (!created) {
        printError("browser: the device cannot render to the window\n");
        prAppExit(b.app, 1);
        return false;
    }
    prUiSetRenderer(b.ui, b.renderer, b.display);
    openTabs(b);
    return true;
}

// Records the window's first frame for the pages. The tabs open once the device is ready (openDevice).
bool open(void* context, PrAppWindow* window, const PrAppFrame* first) {
    Browser& b = *static_cast<Browser*>(context);
    b.pageWindow = *first;
    prAppWindowRequestFrame(window);
    return true;
}

// Returns the causes that asked for the frame `f`, and takes the requests recorded since the last frame. The window
// does not say why it runs a frame, so the causes are what the browser asked for: its requests on the window's thread
// and from other threads, the last frame's outputs, and the changes that the window's compositor counted. A frame that
// none of them asked for is Other.
FrameCauses frameCausesOf(Browser& b, const PrAppFrame& f) {
    FrameCauses causes = b.asked | b.wanted.exchange(0);
    b.asked = 0;
    auto due = [&](PrClockTime at) { return !prClockTimeIsNone(at) && f.time + kDueSlack >= at; };
    if (b.chromeWanted || due(b.chromeDue))
        causes |= frameCauseBit(FrameCause_Chrome);
    if (b.pageWanted || due(b.pageDue))
        causes |= frameCauseBit(FrameCause_Animation);
    if (due(b.imageDue))
        causes |= frameCauseBit(FrameCause_Image);
    if (due(b.statsDue))
        causes |= frameCauseBit(FrameCause_Statistics);
    const FrameState& framed = b.framedState;
    if (!b.framed || f.extent.x != framed.extent.x || f.extent.y != framed.extent.y || !(f.display == framed.display) ||
            !(f.preferences == framed.preferences))
        causes |= frameCauseBit(FrameCause_Window);
    // The window's compositor wants a frame for a commit that changed what it shows, of the chrome or of a page, a
    // scroll or an animation, which its counts tell apart.
    causes &= ~kFrameCompositorAsked;
    if (b.compositor != nullptr) {
        PrLayoutCompositorStats counts = prLayoutCompositorStats(b.compositor);
        uint32_t changes = counts.commits + counts.removals;
        if (b.framed) {
            bool changed = changes != b.framedChanges;
            bool scrolled = counts.scrolls != b.framedScrolls;
            causes |= changed ? frameCauseBit(FrameCause_Commit) : 0;
            causes |= scrolled ? frameCauseBit(FrameCause_Scroll) : 0;
            // After a frame, the compositor wants another only while an animation runs, or for a change since.
            if (b.compositorWanted && !changed && !scrolled)
                causes |= frameCauseBit(FrameCause_Animation);
        }
        b.framedChanges = changes;
        b.framedScrolls = counts.scrolls;
    }
    return causes != 0 ? causes : frameCauseBit(FrameCause_Other);
}

// Each frame builds the chrome, posts the frame to the active tab's view at the extent of the page's box, and presents
// the window's compositor, which renders the chrome with the page in its box. A frame that would show what the window
// shows (frameShowsSame) renders nothing, and does not run the compositor either, whose frame presents. A commit that
// arrives meanwhile therefore stays unshown, and the compositor asks for a frame that shows it.
PrAppOutput frameRun(void* context, PrAppWindow* window, const PrAppFrame* f) {
    Browser& b = *static_cast<Browser*>(context);
    // Until its device is ready, the window shows nothing of the application.
    if (!openDevice(b))
        return PrAppOutput{.settling = true};
    // Waits for the swap chain before building the frame, so that the frame reflects the latest input.
    prDrawDisplayPresenterWait(b.presenter);
    // The images that change over time, such as animated ones, play on the clock of the frames.
    prTextureCacheSetTime(b.textures, f->time);
    tabsRefresh(b);
    prCachePump(b.icons);
    prKitSetStudioPalette(b.kit, f->preferences.colorScheme);
    // The figures change before the chrome is built, so that the statistics panel shows them in this frame.
    b.frameCauses = frameCausesOf(b, *f);
    figureStats(b, f->time);
    PrUiFrameDesc desc = prUiFrameDescFromAppFrame(f);
    prUiFrame(b.ui, &desc, build, &b);
    float ratio = f->display.pixelRatio;
    b.extent = prAppFrameTargetExtent(f);
    b.shownOn = f->display;

    // The page's box, as this frame's layout placed it, in px and in target pixels within the window.
    PrRect page{};
    if (b.chrome.slot != kPrLayoutNodeNone)
        page = prLayoutRectToPx(prLayoutNodeBounds(b.tree, b.chrome.slot, PrLayoutCoordinates_Viewport));
    b.chrome.page = page;
    int32_t left = int32_t(prF32Round(page.left * ratio));
    int32_t top = int32_t(prF32Round(page.top * ratio));
    int32_t right = min(int32_t(prF32Round(page.right * ratio)), int32_t(b.extent.x));
    int32_t bottom = min(int32_t(prF32Round(page.bottom * ratio)), int32_t(b.extent.y));
    b.pageOrigin = PrIVec2{left, top};
    b.pageExtent = PrUVec2{uint32_t(max(right - left, 0)), uint32_t(max(bottom - top, 0))};

    Tab* tab = browserActiveTab(b);
    PrHtmlView* view = tab != nullptr ? tab->view.load() : nullptr;
    bool shows = view != nullptr && b.pageExtent.x != 0 && b.pageExtent.y != 0;
    // The window draws what it drew in the last frame if its compositor would show nothing that the last frame did not
    // (prLayoutCompositorWantsFrame): the chrome's scene and the page's both commit to it. Images that play change on
    // their own, so a frame that an image asked for has changed.
    FrameState state{
        .extent = f->extent,
        .display = f->display,
        .preferences = f->preferences,
        .occluded = prAppWindowIsOccluded(window),
        .textureGeneration = prTextureCacheGeneration(b.textures),
        .compositor = b.compositor,
        .showsPage = shows,
        .pageOrigin = b.pageOrigin,
        .pageExtent = b.pageExtent,
        .zoom = tab != nullptr ? tab->zoom : 1,
    };
    FrameChangeFlags changes = 0;
    if (prLayoutCompositorWantsFrame(b.compositor))
        changes |= FrameChangeFlag_Compositor;
    if ((b.frameCauses & frameCauseBit(FrameCause_Image)) != 0)
        changes |= FrameChangeFlag_Image;
    if (f->capture)
        changes |= FrameChangeFlag_Capture;
    b.frameSkipped = frameShowsSame(b.framedShows ? &b.framedState : nullptr, state, changes);
    b.presented = false;
    b.frameRendered = false;
    b.framePending = false;
    if (shows) {
        // The page sees the window at its zoom: a smaller viewport of larger CSS pixels.
        PrAppFrame shown = *f;
        shown.extent = PrVec2{(page.right - page.left) / tab->zoom, (page.bottom - page.top) / tab->zoom};
        shown.display.pixelRatio = ratio * tab->zoom;
        b.pageWindow = shown;
        // The page runs its frame whether or not the window renders, since its scripts' callbacks run in it.
        prHtmlViewPostFrame(view, &shown, tab->zoom);
    }
    if (!b.frameSkipped)
        prLayoutCompositorFrame(b.compositor);
    if (!b.frameSkipped && !b.presented)
        render(b, nullptr, kBlankCanvas);
    countFrame(b);
    // The pointer shows the document's cursor wherever the page takes the pointer, and the chrome's elsewhere. The page
    // sees the window at its zoom.
    PrAppOutput output = prUiOutput(b.ui);
    b.chromeWanted = output.wantsFrame;
    b.chromeDue = output.frameTime;
    // An animated image changes at a known time, so the window requests a frame for then.
    b.imageDue = prTextureCacheNextFrame(b.textures);
    output.frameTime = prClockTimeEarliest(output.frameTime, b.imageDue);
    b.pageWanted = false;
    b.pageDue = prClockTimeNone();
    if (view != nullptr) {
        bool pagePointer = b.pageButtons != 0 || overPage(b, b.pointer);
        PrVec2 origin{b.chrome.page.left, b.chrome.page.top};
        PrAppOutput placed = prAppOutputPlaced(tab->info.output, origin, tab->zoom);
        b.pageWanted = placed.wantsFrame;
        b.pageDue = placed.frameTime;
        output = prAppOutputMerge(output, placed, pagePointer);
    }
    b.compositorWanted = prLayoutCompositorWantsFrame(b.compositor);
    if (b.compositorWanted || b.framePending)
        output.wantsFrame = true;
    output.settling = output.settling || b.framePending;
    // The statistics panel shows new figures once a second while frames run, whether they render or skip. The count of
    // frames handled changes with every frame, so new figures always change the chrome, and the refresh renders. Frames
    // that only its refresh asked for do not ask for another, so that a page at rest renders nothing for the panel's
    // sake.
    b.statsDue = prClockTimeNone();
    if (b.chrome.statistics && b.statsFrames > b.statsOwn) {
        b.statsDue = b.statsSince + kStatsPeriod;
        output.frameTime = prClockTimeEarliest(output.frameTime, b.statsDue);
    }
    // The state of a skipped frame matches the state whose rendering the window shows. The window may have lost that
    // rendering if it was occluded at any frame since.
    if (b.frameSkipped)
        state.occluded = state.occluded || b.framedState.occluded;
    b.framed = true;
    b.framedShows = b.frameSkipped || b.frameRendered;
    b.framedState = state;
    return output;
}

// The window's input goes to the chrome, and to the active tab's page where the page has it. The pointer goes to the
// page over the page's box, and stays with the page while a button pressed there is held. The keyboard goes to the page
// while nothing of the chrome has focus. The chrome sees every move of the pointer, so that its hover follows the
// pointer out of it, and every press, so that a press in the page closes its menus. A key bound to one of the browser's
// commands runs it wherever focus is: through the chrome's scope while the chrome has the keyboard, and ahead of the
// page while the page has it.
void eventRun(void* context, PrAppWindow* window, const PrAppEvent* e) {
    Browser& b = *static_cast<Browser*>(context);
    Tab* tab = browserActiveTab(b);
    PrHtmlView* view = tab != nullptr ? tab->view.load() : nullptr;
    bool toPageToo = false;
    switch (e->kind) {
        case PrAppEventKind_CloseRequested:
            prAppStop(b.app);
            return;
        case PrAppEventKind_KeyDown:
            if (view != nullptr && pageHasKeys(b) && commandsRunChord(b, *e)) {
                b.asked |= frameCauseBit(FrameCause_Input);
                prAppWindowRequestFrame(window);
                return;
            }
            if (view != nullptr)
                prHtmlViewPostEvent(view, e);
            break;
        case PrAppEventKind_KeyUp:
        case PrAppEventKind_Text:
        case PrAppEventKind_Paste:
        case PrAppEventKind_CompositionUpdate:
        case PrAppEventKind_CompositionEnd:
            if (view != nullptr && pageHasKeys(b)) {
                prHtmlViewPostEvent(view, e);
                return;
            }
            break;
        case PrAppEventKind_PointerMove:
            b.pointer = e->pointer.position;
            toPageToo = b.pageButtons != 0 || overPage(b, e->pointer.position);
            break;
        case PrAppEventKind_PointerDown:
            b.pointer = e->pointer.position;
            if (overPage(b, e->pointer.position)) {
                b.pageButtons |= 1u << e->pointer.button;
                b.chrome.releaseFocus = true;
                toPageToo = true;
            }
            break;
        case PrAppEventKind_PointerUp:
            b.pointer = e->pointer.position;
            toPageToo = (b.pageButtons & (1u << e->pointer.button)) != 0;
            b.pageButtons &= ~(1u << e->pointer.button);
            break;
        case PrAppEventKind_Scroll:
            if (view != nullptr && overPage(b, e->scroll.position)) {
                PrAppEvent moved = toPage(b, *tab, *e);
                prHtmlViewPostEvent(view, &moved);
                if (prLayoutCompositorWantsFrame(b.compositor)) {
                    b.asked |= frameCauseBit(FrameCause_Input);
                    prAppWindowRequestFrame(window);
                }
                return;
            }
            break;
        default:
            break;
    }
    if (toPageToo && view != nullptr) {
        PrAppEvent moved = toPage(b, *tab, *e);
        prHtmlViewPostEvent(view, &moved);
    }
    prUiPushEvent(b.ui, kPrUiViewportMain, e);
    b.asked |= frameCauseBit(FrameCause_Input);
    prAppWindowRequestFrame(window);
}

// The window's frames and input, each timed toward the window's thread's time in the statistics.
PrAppOutput frame(void* context, PrAppWindow* window, const PrAppFrame* f) {
    Browser& b = *static_cast<Browser*>(context);
    PrClockTime began = prClockNow(b.clock);
    b.frameRendered = false;
    b.frameSkipped = false;
    PrAppOutput output = frameRun(context, window, f);
    double took = prClockNow(b.clock) - began;
    // A rendered frame's own work leaves out what it waited for the display and took to submit.
    if (b.frameRendered) {
        PrDrawDisplayPresentTimes times = prDrawDisplayPresenterTimes(b.presenter);
        b.statsCpu += took - times.wait - times.submit;
        b.statsWait += times.wait;
        b.statsSubmit += times.submit;
        b.statsLongestFrame = took > b.statsLongestFrame ? took : b.statsLongestFrame;
    } else if (b.frameSkipped) {
        b.statsSkippedCpu += took;
    }
    if (browserCollectsStats(b))
        readWork(b);
    return output;
}

void event(void* context, PrAppWindow* window, const PrAppEvent* e) {
    Browser& b = *static_cast<Browser*>(context);
    PrClockTime began = prClockNow(b.clock);
    eventRun(context, window, e);
    double took = prClockNow(b.clock) - began;
    ++b.statsEventCount;
    b.statsEvents += took;
    b.statsLongestEvent = took > b.statsLongestEvent ? took : b.statsLongestEvent;
}

// Captures the window's next frame through its presenter, or answers with no pixels before it has one.
void capture(void* context, PrAppCapturedFn captured, void* capturedContext) {
    Browser& b = *static_cast<Browser*>(context);
    if (b.presenter == nullptr) {
        captured(capturedContext, PrPixelView{});
        return;
    }
    prDrawDisplayPresenterRequestCapture(b.presenter, captured, capturedContext);
}

} // namespace

void browserWantFrame(Browser& b, FrameCauses causes) {
    uint32_t was = b.wanted.load();
    while (!b.wanted.cas(was, was | causes)) {
    }
    if (b.app != nullptr && was == 0)
        prAppWake(b.app);
}

bool browserCollectsStats(const Browser& b) {
    return b.stats || b.chrome.statistics;
}

PrStatus browserCacheStatus(const Browser& b) {
    if (b.cacheOpened != PrStatus_Ok)
        return b.cacheOpened;
    return b.cache != nullptr ? prStorageStatus(b.cache) : PrStatus_Ok;
}

Tab* PR_NULLABLE browserActiveTab(const Browser& b) {
    return tabFromId(b, prKitTabsSelected(b.tabStrip));
}

void browserPresent(Browser& b, const PrDrawPlay* play, PrColor16 canvas) {
    b.presented = true;
    render(b, play, canvas);
}

PrAffine2 browserTarget(const Browser& b) {
    float ratio = b.shownOn.pixelRatio;
    return prAffine2Scale(PrVec2{ratio, ratio});
}

bool browserOpen(Browser& b, PrApp* app) {
    b.app = app;
    tabsSetLanguages(b, app);
    tabsSetTimeZone(b, app);
    PrAppWindowDesc desc{
        .title = "Prax",
        .extent = {1280, 860},
        .handler = {.context = &b, .open = open, .frame = frame, .event = event},
    };
    if (prAppWindowCreate(app, &desc, &b.window) != PrStatus_Ok) {
        printError("browser: the window could not be created\n");
        prAppExit(app, 1);
        return false;
    }
    prAppWindowSetCapture(b.window, capture, &b);
    // The chrome's menus and popups show in separate platform windows when the application runs the Desktop window
    // model.
    prUiSetWindow(b.ui, b.window);
    semanticsOpen(b);
    return true;
}

// A wake from a tab's thread or from the texture cache asks for a frame, if one asked for it since the last, and
// records what asked. A change of the user's languages or of the system's time zone goes to the pages.
void browserEvent(Browser& b, PrApp* app, const PrAppEvent* e) {
    if (e->kind == PrAppEventKind_LocaleChanged)
        tabsSetLanguages(b, app);
    if (e->kind == PrAppEventKind_TimeZoneChanged)
        tabsSetTimeZone(b, app);
    if (e->kind != PrAppEventKind_Wake || b.window == nullptr)
        return;
    semanticsRefresh(b);
    FrameCauses causes = b.wanted.exchange(0);
    if (causes == 0)
        return;
    b.asked |= causes;
    prAppWindowRequestFrame(b.window);
}

void browserClose(Browser& b) {
    chromeClose(b);
    tabsShutdown(b);
    semanticsClose(b);
    // The portals' windows close first, with their presenters.
    prUiSetWindow(b.ui, nullptr);
    prUiSetRenderer(b.ui, nullptr, nullptr);
    prDrawDisplayPresenterDestroy(b.presenter);
    prDrawDisplayDestroy(b.display);
    // The renderer uses the glyph decoder, and the decoder uses the cache, so they are destroyed in that order.
    prDrawRendererDestroy(b.rasterizer);
    prTextureCacheDestroy(b.rasterizerTextures);
    prGpuDeviceDestroy(b.memory);
    prDrawRendererDestroy(b.content);
    prDrawRendererDestroy(b.renderer);
    prDrawGlyphDecoderSetDestroy(b.glyphs);
    prKitSetTextures(b.kit, nullptr);
    prTextureCacheDestroy(b.textures);
}

} // namespace browser
