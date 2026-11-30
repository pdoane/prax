// The browser's window: the chrome and the active tab's page presented together, and the window's input routed to them.
//
// A frame builds the chrome, posts the frame to the active tab's view at the extent of the page's box, and presents the
// tab's compositor. The compositor's present renders the page's list into the page's box and the chrome's list over the
// whole window, in one pass. A frame that would show what the window shows renders nothing, and the window keeps its
// pixels.

#include "apps/browser/browser.h"

#include "pr/draw_list.h"
#include "pr/draw_select.h"
#include "pr/float.h"
#include "pr/kit_theme.h"
#include "pr/layout_query.h"
#include "pr/layout_tree.h"
#include "pr/layout_unit.h"
#include "pr/min_max.h"
#include "pr/print.h"
#include "pr/status.h"
#include "pr/string.h"
#include "pr/time.h"

#include "apps/browser/chrome.h"
#include "apps/browser/commands.h"
#include "apps/browser/tab.h"

namespace browser {

using namespace pr;

namespace {

// The color that the page's box shows before its page has a frame to present.
constexpr PrColor kBlankCanvas{1, 1, 1, 1};

// How early a frame may run before the time that an output asked for it at, in seconds, and still be the frame that it
// asked for. The window runs that frame at the display's refresh at or after the time.
constexpr double kDueSlack = 0.002;

void build(void* context, PrUi*, const PrUiRound*) {
    chromeBuild(*static_cast<Browser*>(context));
}

// Plays the chrome's scene into its list in target pixels at `ratio`, each scroll container at the tree's offset for
// it. The chrome leaves the page's box empty. Returns true if the list is the one that the last frame played: the tree
// gave the same scene, which it does while nothing that a scene reads changed, at the same offsets and ratio.
bool playChrome(Browser& b, float ratio) {
    const PrLayoutScene* scene = prLayoutTreeScene(b.tree);
    Array<PrLayoutSceneScroll> scrolls(prLayoutSceneScrolls(b.tree, scene, nullptr, 0));
    prLayoutSceneScrolls(b.tree, scene, scrolls.data(), scrolls.count());
    bool same = b.framed && scene == b.scene && ratio == b.framedState.display.pixelRatio &&
        scrolls.count() == b.scrolls.count();
    for (uint32_t i = 0; i < scrolls.count() && same; ++i) {
        const PrLayoutSceneScroll& now = scrolls[i];
        const PrLayoutSceneScroll& was = b.scrolls[i];
        same = now.node == was.node && now.offset.x == was.offset.x && now.offset.y == was.offset.y;
    }
    // The scene that the browser held is released after the comparison, so that a new scene cannot take its address.
    prLayoutSceneRelease(b.scene);
    b.scene = scene;
    b.scrolls = move(scrolls);
    PrLayoutScenePlayOptions options = prLayoutScenePlayOptionsDefault();
    options.scrolls = b.scrolls.data();
    options.scrollCount = b.scrolls.count();
    options.canvasFilled = true;
    prDrawListClear(b.chromeList);
    prDrawListPushTransformAffine2(b.chromeList, prAffine2Scale(PrVec2{ratio, ratio}));
    prLayoutScenePlay(scene, b.chromeList, &options);
    prDrawListPopTransform(b.chromeList);
    return same;
}

// ---------------------------------------------------------------------------------------------------------------------
// Presenting

// Makes the frames' statistics into the figures that the panel and --stats show, once a second of frame time has passed
// since the last figures, prints them under --stats, and starts counting again. `now` is the frame's time, and the
// frame itself counts toward the next figures. The frame that the panel's refresh asks for a second after the last
// figures may run up to kDueSlack early, and makes the figures.
void figureStats(Browser& b, double now) {
    if (b.statsSince == 0)
        b.statsSince = now;
    double elapsed = now - b.statsSince;
    if (elapsed + kDueSlack < 1)
        return;
    double frames = b.statsRendered != 0 ? double(b.statsRendered) : 1;
    double gpu = double(b.statsGpu.exchange(0)) / 1000;
    FrameFigures& shown = b.statsShown;
    shown = FrameFigures{
        .handled = b.framesHandled,
        .rendered = b.framesRendered,
        .averages = {
            .framesPerSecond = double(b.statsRendered) / elapsed,
            .cpu = b.statsCpu / frames,
            .wait = b.statsWait / frames,
            .gpu = gpu / frames,
        },
        .skipped = b.statsSkipped,
        .draw = b.statsLast,
        .pixels = b.statsPixels,
    };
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
    b.statsCpu = 0;
    b.statsWait = 0;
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

// Renders a frame and presents it: the page's list, if there is one, in the page's rectangle, and the chrome's list
// over the whole window. The pass clears to the page's canvas color, which fills the canvas in place of the page's
// list. The chrome's panels cover the rest of the window. A swap chain that holds more than 8-bit sRGB takes the frame
// through the display shader.
void render(Browser& b, PrDrawList* PR_NULLABLE page, PrColor canvas) {
    PrGpuSwapChainFrame frame{};
    PrGpuCommands* commands = nullptr;
    PrTimePerf began = prTimePerfNow();
    if (b.extent.x == 0 || b.extent.y == 0 || prGpuSwapChainAcquire(b.swapChain, b.extent, &frame) != PrStatus_Ok ||
            !prGpuCommandsBegin(b.device, nullptr, &commands))
        return;
    PrTimePerf acquired = prTimePerfNow();
    PrGpuSwapChainInfo info = prGpuSwapChainInfo(b.swapChain);
    bool mapped = info.format != PrGpuFormat_Bgra8 || info.space != PrColorSpace_Srgb;
    if (mapped) {
        PrUVec2 held = b.rendered.id != 0 ? prGpuTextureExtent(b.device, b.rendered) : PrUVec2{};
        if (b.rendered.id == 0 || b.extent.x > held.x || b.extent.y > held.y) {
            prGpuTextureRelease(b.device, b.rendered);
            PrGpuTextureDesc desc = prGpuTextureDesc2d(
                PrGpuFormat_Rgba16F, b.extent, PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
            b.rendered = PrGpuTexture{};
            prGpuTextureCreate(b.device, &desc, &b.rendered);
        }
    }
    PrGpuTexture target = mapped ? b.rendered : frame.color;
    PrPixelFormat format = PrPixelFormat(mapped ? PrPixelFormat_RgbaF16 : PrPixelFormat_Bgra8);
    if (page != nullptr) {
        PrDrawTarget into{.extent = b.pageExtent, .format = format, .commands = commands};
        prDrawFramePrepare(b.pageFrame, page, &into);
    }
    PrDrawTarget window{.extent = b.extent, .format = format, .commands = commands};
    prDrawFramePrepare(b.chromeFrame, b.chromeList, &window);
    // This frame is also a frame of the cache. The trim may evict a texture that no frame has drawn since the last trim
    // and that nothing else holds.
    prTextureCacheTrim(b.textures);
    PrGpuSubresources all{};
    prGpuCommandsTextureBarrier(commands, target, all, mapped ? PrGpuAccessFlag_ShaderRead : PrGpuAccessFlag_Discard,
        PrGpuAccessFlag_ColorAttachment);
    PrGpuPassDesc pass = prGpuPassDescColor(
        target, PrGpuLoad_Clear, PrColor{canvas.r * canvas.a, canvas.g * canvas.a, canvas.b * canvas.a, canvas.a});
    PrGpuPass* encoder = prGpuPassBegin(commands, &pass);
    if (page != nullptr)
        prDrawFrameRender(b.pageFrame, encoder, b.pageOrigin);
    prDrawFrameRender(b.chromeFrame, encoder, PrIVec2{0, 0});
    prGpuPassEnd(encoder);
    if (mapped) {
        prGpuCommandsTextureBarrier(commands, target, all, PrGpuAccessFlag_ColorAttachment, PrGpuAccessFlag_ShaderRead);
        prGpuCommandsTextureBarrier(commands, frame.color, all, PrGpuAccessFlag_Discard,
            PrGpuAccessFlag_ColorAttachment);
        PrGpuPassDesc shown = prGpuPassDescColor(frame.color, PrGpuLoad_Discard, PrColor{});
        encoder = prGpuPassBegin(commands, &shown);
        PrDrawDisplayDesc mapping{.target = info.space, .headroom = b.shownOn.headroom, .gamut = b.shownOn.gamut};
        prDrawDisplayDraw(b.display, encoder, target, &mapping);
        prGpuPassEnd(encoder);
    }
    prGpuCommandsTextureBarrier(commands, frame.color, all, PrGpuAccessFlag_ColorAttachment, PrGpuAccessFlag_Present);
    prGpuSwapChainPresent(b.swapChain, commands);
    bool collects = browserCollectsStats(b);
    if (collects) {
        prGpuCommandsOnDone(commands, [](void* PR_NULLABLE context, PrGpuOutcome, double seconds) {
            static_cast<Browser*>(context)->statsGpu.fetchAdd(uint64_t(seconds * 1e6));
        }, &b);
    }
    prGpuCommandsSubmit(commands);
    PrTimePerf now = prTimePerfNow();
    b.frameRendered = true;
    ++b.framesRendered;
    ++b.statsRendered;
    b.statsCpu += prTimePerfMilliseconds(began, now);
    b.statsWait += prTimePerfMilliseconds(began, acquired);
    b.statsLast = prDrawFrameStats(page != nullptr ? b.pageFrame : b.chromeFrame);
    PrUVec2 drawn = page != nullptr ? b.pageExtent : b.extent;
    b.statsPixels = uint64_t(drawn.x) * drawn.y;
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

// Returns true if the window can render. Makes the swap chain, the renderer and the tabs once the device is ready. The
// pages hold the device, so a lost device stops the browser, and so does a failed creation.
bool openDevice(Browser& b) {
    if (b.device == nullptr || !prGpuDeviceIsReady(b.device))
        return false;
    if (prGpuDeviceIsLost(b.device)) {
        printError("browser: no GPU device to render with ({})\n", prStatusName(prGpuDeviceLostStatus(b.device)));
        prAppStop(b.app);
        return false;
    }
    if (b.swapChain != nullptr)
        return true;
    PrSurface surface{};
    PrGpuSwapChainDesc swapChain{.intent = PrGpuSwapChainIntent_Hdr};
    // If an image arrives after a frame drew without it, the cache requests a frame that draws it.
    PrTextureCacheDesc textures = prTextureCacheDescDefault(b.device);
    textures.tasks = b.pool;
    textures.arrived = [](void* PR_NULLABLE context) {
        browserWantFrame(*static_cast<Browser*>(context), frameCauseBit(FrameCause_Image));
    };
    textures.arrivedContext = &b;
    b.textures = prTextureCacheCreate(&textures);
    prKitSetTextures(b.kit, b.textures);
    if (prAppWindowSurface(b.window, &surface) != PrStatus_Ok ||
            prGpuSwapChainCreate(b.device, &surface, &swapChain, &b.swapChain) != PrStatus_Ok ||
            prDrawRendererCreate(PrDrawRendererBackend_Default, b.device, nullptr, &b.renderer) != PrStatus_Ok ||
            prDrawDisplayCreate(b.device, &b.display) != PrStatus_Ok) {
        printError("browser: the device cannot render to the window\n");
        prAppStop(b.app);
        return false;
    }
    b.pageFrame = prDrawFrameCreate(b.renderer);
    b.chromeFrame = prDrawFrameCreate(b.renderer);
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

// Returns the causes that asked for the frame `f`, whose active tab is `tab`, and takes the requests recorded since the
// last frame. The window does not say why it runs a frame, so the causes are what the browser asked for: its requests
// on the window's thread and from other threads, the last frame's outputs, and the changes that the active tab's
// compositor counted. A frame that none of them asked for is Other.
FrameCauses frameCausesOf(Browser& b, const PrAppFrame& f, const Tab* PR_NULLABLE tab) {
    FrameCauses causes = b.asked | b.wanted.exchange(0);
    b.asked = 0;
    auto due = [&](double at) { return at != 0 && f.time + kDueSlack >= at; };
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
    // The compositor wants a frame for a commit, a scroll or an animation, which its counts tell apart. Its counts are
    // compared only with those of the same compositor: a frame that shows another tab has its own causes.
    causes &= ~kFrameCompositorAsked;
    const PrLayoutCompositor* compositor = tab != nullptr ? tab->compositor : nullptr;
    if (compositor != nullptr) {
        PrLayoutCompositorStats counts = prLayoutCompositorStats(compositor);
        uint32_t changes = counts.commits + counts.removals;
        if (compositor == framed.compositor) {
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
// the tab's compositor, which renders the page with the chrome over it. A tab with no frame to present yet renders the
// chrome over a blank page. A frame that would show what the window shows (frameShowsSame) renders nothing, and does
// not run the compositor either, whose frame presents. A commit that arrives meanwhile therefore stays unshown, and the
// compositor asks for a frame that shows it.
PrAppOutput frame(void* context, PrAppWindow* window, const PrAppFrame* f) {
    Browser& b = *static_cast<Browser*>(context);
    if (!openDevice(b))
        return PrAppOutput{};
    prGpuSwapChainWait(b.swapChain);
    // The images that change over time, such as animated ones, play on the clock of the frames.
    prTextureCacheSetTime(b.textures, f->time);
    tabsRefresh(b);
    prCachePump(b.icons);
    if (f->preferences.colorScheme != b.scheme) {
        b.scheme = f->preferences.colorScheme;
        PrKitThemeVariant variant =
            b.scheme == PrAppColorScheme_Dark ? PrKitThemeVariant_Dark : PrKitThemeVariant_Light;
        PrKitTheme theme = prKitThemeStudio(variant, b.fonts);
        prKitSetTheme(b.kit, &theme);
    }
    // The figures change before the chrome is built, so that the statistics panel shows them in this frame.
    b.frameCauses = frameCausesOf(b, *f, browserActiveTab(b));
    figureStats(b, f->time);
    PrUiFrameDesc desc{
        .time = f->time,
        .delta = f->delta,
        .extent = f->extent,
        .maxRounds = 4,
        .display = f->display,
        .preferences = f->preferences,
    };
    prUiFrame(b.ui, &desc, build, &b);
    float ratio = f->display.pixelRatio;
    bool chromeSame = playChrome(b, ratio);
    b.extent = PrUVec2{uint32_t(prF32Round(f->extent.x * ratio)), uint32_t(prF32Round(f->extent.y * ratio))};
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
    // The page draws what it drew in the last frame if its compositor would show nothing that the last frame did not
    // (prLayoutCompositorWantsFrame). Images that play change on their own, so a frame that an image asked for has
    // changed.
    FrameState state{
        .extent = f->extent,
        .display = f->display,
        .preferences = f->preferences,
        .occluded = prAppWindowIsOccluded(window),
        .textureGeneration = prTextureCacheGeneration(b.textures),
        .compositor = tab != nullptr ? tab->compositor : nullptr,
        .showsPage = shows,
        .pageOrigin = b.pageOrigin,
        .pageExtent = b.pageExtent,
        .zoom = tab != nullptr ? tab->zoom : 1,
    };
    FrameChangeFlags changes = 0;
    if (!chromeSame)
        changes |= FrameChangeFlag_Chrome;
    if (shows && prLayoutCompositorWantsFrame(tab->compositor))
        changes |= FrameChangeFlag_Page;
    if ((b.frameCauses & frameCauseBit(FrameCause_Image)) != 0)
        changes |= FrameChangeFlag_Image;
    b.frameSkipped = frameShowsSame(b.framedShows ? &b.framedState : nullptr, state, changes);
    b.presented = false;
    b.frameRendered = false;
    if (shows) {
        // The page sees the window at its zoom: a smaller viewport of larger CSS pixels.
        PrAppFrame shown = *f;
        shown.extent = PrVec2{(page.right - page.left) / tab->zoom, (page.bottom - page.top) / tab->zoom};
        shown.display.pixelRatio = ratio * tab->zoom;
        if (b.trace && (shown.extent.x != b.pageWindow.extent.x || shown.extent.y != b.pageWindow.extent.y))
            printError("[{:.3f}] window asks for viewport {:.0f}x{:.0f}\n", prTimeMonotonicMilliseconds() / 1000,
                shown.extent.x, shown.extent.y);
        b.pageWindow = shown;
        // The page runs its frame whether or not the window renders, since its scripts' callbacks run in it.
        prHtmlViewPostFrame(view, &shown);
        if (!b.frameSkipped)
            prLayoutCompositorFrame(tab->compositor);
    }
    if (!b.frameSkipped && !b.presented)
        render(b, nullptr, kBlankCanvas);
    countFrame(b);
    // The pointer shows the document's cursor wherever the page takes the pointer, and the chrome's elsewhere. The page
    // sees the window at its zoom.
    PrAppOutput output = prUiOutput(b.ui);
    b.chromeWanted = output.wantsFrame;
    b.chromeDue = output.frameTime;
    // An image that plays shows its next picture at a known time. The window draws a frame then.
    double next = prTextureCacheNextFrame(b.textures);
    b.imageDue = next;
    if (next != 0 && (output.frameTime == 0 || next < output.frameTime))
        output.frameTime = next;
    b.pageWanted = false;
    b.pageDue = 0;
    if (view != nullptr) {
        bool pagePointer = b.pageButtons != 0 || overPage(b, b.pointer);
        PrVec2 origin{b.chrome.page.left, b.chrome.page.top};
        PrAppOutput placed = prAppOutputPlaced(tab->info.output, origin, tab->zoom);
        b.pageWanted = placed.wantsFrame;
        b.pageDue = placed.frameTime;
        output = prAppOutputMerge(output, placed, pagePointer);
    }
    b.compositorWanted = tab != nullptr && prLayoutCompositorWantsFrame(tab->compositor);
    if (b.compositorWanted)
        output.wantsFrame = true;
    // The statistics panel shows new figures once a second while frames run, whether they render or skip. The count of
    // frames handled changes with every frame, so new figures always change the chrome, and the refresh renders. Frames
    // that only its refresh asked for do not ask for another, so that a page at rest renders nothing for the panel's
    // sake.
    b.statsDue = 0;
    if (b.chrome.statistics && b.statsFrames > b.statsOwn) {
        b.statsDue = b.statsSince + 1;
        if (output.frameTime == 0 || b.statsDue < output.frameTime)
            output.frameTime = b.statsDue;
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
void event(void* context, PrAppWindow* window, const PrAppEvent* e) {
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
                if (prLayoutCompositorWantsFrame(tab->compositor)) {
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

// Opens the browser's window. The window renders once the device is ready, and its close stops the application.
bool start(void* context, PrApp* app) {
    Browser& b = *static_cast<Browser*>(context);
    b.app = app;
    PrAppWindowDesc desc{
        .title = "Prax",
        .extent = {1280, 860},
        .handler = {.context = &b, .open = open, .frame = frame, .event = event},
    };
    if (prAppWindowCreate(app, &desc, &b.window) != PrStatus_Ok)
        return false;
    prUiSetWindow(b.ui, b.window);
    return true;
}

// A wake from a tab's thread or from the texture cache asks for a frame, if one asked for it since the last, and
// records what asked.
void appEvent(void* context, PrApp*, const PrAppEvent* e) {
    Browser& b = *static_cast<Browser*>(context);
    if (e->kind != PrAppEventKind_Wake || b.window == nullptr)
        return;
    FrameCauses causes = b.wanted.exchange(0);
    if (causes == 0)
        return;
    b.asked |= causes;
    prAppWindowRequestFrame(b.window);
}

void shutdown(void* context, PrApp*) {
    Browser& b = *static_cast<Browser*>(context);
    tabsShutdown(b);
    if (b.device != nullptr)
        prGpuTextureRelease(b.device, b.rendered);
    prDrawDisplayDestroy(b.display);
    prDrawFrameDestroy(b.pageFrame);
    prDrawFrameDestroy(b.chromeFrame);
    prDrawRendererDestroy(b.renderer);
    prKitSetTextures(b.kit, nullptr);
    prTextureCacheDestroy(b.textures);
    prGpuSwapChainDestroy(b.swapChain);
    prGpuDeviceDestroy(b.device);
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

Tab* PR_NULLABLE browserActiveTab(const Browser& b) {
    return tabFromId(prKitTabsSelected(b.tabStrip));
}

void browserPresent(Browser& b, PrDrawList* list, PrColor16 canvas) {
    b.presented = true;
    render(b, list, prColorFromColor16(canvas));
}

PrAppHandler browserHandler(Browser& b) {
    return PrAppHandler{.context = &b, .start = start, .event = appEvent, .shutdown = shutdown};
}

} // namespace browser
