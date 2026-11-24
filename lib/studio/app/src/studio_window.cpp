// Studio's windows: the kit and what it draws with, the swap chain on the application's device, the frames that run the
// application's rounds and render them, and the windows of the portals that float over the application.

#include "pr/studio_window.h"

#include "pr/alloc.h"
#include "pr/float.h"
#include "pr/kit_panel.h"
#include "pr/kit_theme.h"
#include "pr/layout_frame.h"
#include "pr/mem.h"
#include "pr/time.h"

#include "studio/app/src/studio_app_shared.h"

namespace pr_impl {

namespace {

PrKitThemeVariant variantOf(PrAppColorScheme scheme) {
    return scheme == PrAppColorScheme_Dark ? PrKitThemeVariant_Dark : PrKitThemeVariant_Light;
}

// Declares a round: a panel on the app background that fills the viewport, and the application's round under it. The
// background reaches under the system's bars, and the panel pads its content to the safe area.
void build(void* context, PrUi*, const PrUiRound*) {
    PrStudioWindow* w = static_cast<PrStudioWindow*>(context);
    // Over a backdrop, the window's panel leaves the canvas transparent, so that the backdrop shows.
    bool opaque = w->backdrop == PrAppWindowBackdrop_Opaque;
    PrAppInsets safe = w->safeArea;
    PrKitPanelStyle style{
        .box = {
            .overflow = PrKitOverflow_Clip,
            .padding = {safe.top, safe.right, safe.bottom, safe.left},
            .place = {.width = prKitPercent(100), .height = prKitPercent(100)},
        },
        .background = PrKitBackground(opaque ? PrKitBackground_App : PrKitBackground_None),
    };
    PrLayoutNode window = prKitPanel(w->kit, kPrLayoutNodeNone, {}, style);
    if (w->desc.decoration != PrAppWindowDecoration_Custom) {
        w->desc.build(w->desc.context, w, window, w->extent);
        return;
    }
    // The application's title bar is at the top of the panel, and the application fills the rest. While the frame has
    // no title bar, as in fullscreen, the title bar's content stays, in a plain row (prKitTitleBar).
    bool maximized = prAppWindowState(w->appWindow) == PrAppWindowState_Maximized;
    PrLayoutNode bar = prKitTitleBar(w->kit, window, {.bar = w->titleBar, .maximized = maximized});
    if (w->desc.titleBar != nullptr)
        w->desc.titleBar(w->desc.context, w, bar);
    PrKitBoxStyle rest{.place = {.flex = PrKitFlex_Fill}};
    PrLayoutNode root = prKitBox(w->kit, window, PrKitBox{}, rest);
    // With nothing focused, a key starts at the application's root, under the title bar, as it does without one.
    prUiSetKeyRoot(w->ui, root);
    w->desc.build(w->desc.context, w, root, w->extent);
}

// Makes the target's swap chain for `appWindow` with `intent`, presenting alpha if `transparent`, and its frame, on the
// application's device, which is ready (studioAppMakeDevice). Returns why if the swap chain cannot be made.
PrStatus openTarget(StudioAppState* app, StudioWindowTarget* target, PrAppWindow* appWindow, PrGpuSwapChainIntent intent,
        bool transparent) {
    // Presenting alpha costs the compositor a blend, so that a change to or from it makes the swap chain again.
    if (target->swapChain != nullptr && target->generation == app->generation && target->transparent == transparent)
        return PrStatus_Ok;
    studioWindowTargetClose(app, target);
    PrSurface surface{};
    PrGpuSwapChainFlags flags = transparent ? PrGpuSwapChainFlags(PrGpuSwapChainFlag_Transparent) : 0;
    PrGpuSwapChainDesc desc{.intent = intent, .flags = flags};
    target->intent = intent;
    target->transparent = transparent;
    PrStatus status = prAppWindowSurface(appWindow, &surface);
    if (status == PrStatus_Ok)
        status = prGpuSwapChainCreate(app->device, &surface, &desc, &target->swapChain);
    if (status != PrStatus_Ok) {
        studioWindowTargetClose(app, target);
        return status;
    }
    target->frame = prDrawFrameCreate(app->renderer);
    target->graph = prGpuGraphCreate(app->device, nullptr);
    target->generation = app->generation;
    return PrStatus_Ok;
}

// Makes the window's swap chain with the desc's intent. A window over a backdrop presents alpha.
PrStatus openSwapChain(PrStudioWindow* w) {
    bool transparent = w->backdrop != PrAppWindowBackdrop_Opaque;
    return openTarget(w->studio, &w->target, w->appWindow, w->desc.intent, transparent);
}

// Tells the application when the window stops drawing, and when it draws again.
void reportDrawStatus(PrStudioWindow* w, PrStatus status) {
    if (status == w->drawStatus)
        return;
    w->drawStatus = status;
    if (w->desc.drawStatus != nullptr)
        w->desc.drawStatus(w->desc.context, w, status);
}

// Returns true if the swap chain holds more than 8-bit sRGB, which the list then renders into a texture of its own for.
// Otherwise writes the drawable's pixel format to `direct`. The swap chain chooses its format for the window's display,
// and chooses again if the display changes, so a frame asks after it acquires its texture.
bool mapsToDisplay(const StudioWindowTarget& target, PrPixelFormat* direct) {
    PrGpuSwapChainInfo info = prGpuSwapChainInfo(target.swapChain);
    return info.space != PrColorSpace_Srgb || !prGpuFormatToPixelFormat(info.format, direct) ||
        *direct == PrPixelFormat_RgbaF16;
}

// Returns the texture of half floats that a frame of `extent` renders into, made again when the window grows past it.
PrGpuTexture renderedFor(StudioAppState* app, StudioWindowTarget& target, PrUVec2 extent) {
    PrGpuDevice* device = app->device;
    PrUVec2 held = target.rendered.id != 0 ? prGpuTextureExtent(device, target.rendered) : PrUVec2{};
    if (target.rendered.id == 0 || extent.x > held.x || extent.y > held.y) {
        prGpuTextureRelease(device, target.rendered);
        PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba16F, extent,
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        target.rendered = PrGpuTexture{};
        prGpuTextureCreate(device, &desc, &target.rendered);
    }
    return target.rendered;
}

// Receives the texels of a frame that the swap chain captured, in the swap chain's format. Converts them to 8-bit RGBA
// with encoded sRGB and premultiplied alpha, and passes them to the window's capture callback (prGpuCaptureToRgba8). A
// format that holds no sRGB, such as the HDR10 format, yields no pixels. Called on the device's thread.
void captured(void* PR_NULLABLE context, PrPixelView texels, PrGpuFormat format) {
    PrStudioWindow* w = static_cast<PrStudioWindow*>(context);
    PrUVec2 extent = texels.extent;
    RawArray<uint8_t> rgba;
    rgba.resize(extent.x * extent.y * 4);
    PrPixels pixels{rgba.data, size_t(extent.x) * 4, extent};
    if (prGpuCaptureToRgba8(texels, format, pixels))
        w->capture(w->captureContext, prPixelsView(pixels));
    else
        w->capture(w->captureContext, PrPixelView{});
    rgba.reset();
}

// What a frame's 2D prepares and renders with, which the graph's work and pass read while it records.
struct FrameDraw {
    PrDrawFrame* frame;
    const PrDrawList* list;
    PrDrawTarget target;
};

void prepareFrame(void* PR_NULLABLE context, PrGpuCommands* commands) {
    FrameDraw& d = *static_cast<FrameDraw*>(context);
    d.target.commands = commands;
    prDrawFramePrepare(d.frame, d.list, &d.target);
}

void renderFrame2d(void* PR_NULLABLE context, PrGpuPass* pass) {
    const FrameDraw& d = *static_cast<const FrameDraw*>(context);
    prDrawFrameRender(d.frame, pass, PrIVec2{0, 0});
}

// Renders `list` into the target's swap chain at `extent` target pixels and presents it, clearing to `canvas`, which is
// premultiplied. The target's graph, which the caller began, may hold the passes of GPU views that the list's play
// rendered, which write `rendered`: the graph records them first, and then the list, which draws their textures. A swap
// chain that holds more than 8-bit sRGB on a device without the display shader shows nothing.
void render(StudioAppState* studio, StudioWindowTarget& target, PrDrawList* list, PrUVec2 extent, PrColor canvas,
        const PrAppDisplay& display, const RawArray<PrGpuGraphTexture>& rendered) {
    PrGpuDevice* device = studio->device;
    PrGpuSwapChainFrame frame{};
    PrGpuCommands* commands = nullptr;
    if (prGpuSwapChainAcquire(target.swapChain, extent, &frame) != PrStatus_Ok ||
            !prGpuCommandsBegin(device, nullptr, &commands))
        return;
    PrPixelFormat direct = PrPixelFormat_Bgra8;
    bool mapped = mapsToDisplay(target, &direct);
    PrDrawDisplay* shader = mapped ? studioAppDisplay(studio) : nullptr;
    if (mapped && shader == nullptr) {
        prGpuCommandsCancel(commands);
        return;
    }
    // If the swap chain changes to 8-bit sRGB, for example after a move to an SDR display, the half-float texture is
    // freed.
    if (!mapped && target.rendered.id != 0) {
        prGpuTextureRelease(device, target.rendered);
        target.rendered = PrGpuTexture{};
    }
    PrGpuTexture into = mapped ? renderedFor(studio, target, extent) : frame.color;
    PrPixelFormat format = PrPixelFormat(mapped ? PrPixelFormat_RgbaF16 : direct);

    PrGpuGraph* graph = target.graph;
    FrameDraw* draw = static_cast<FrameDraw*>(prGpuGraphAlloc(graph, sizeof(FrameDraw)));
    *draw = FrameDraw{target.frame, list, PrDrawTarget{.extent = extent, .format = format}};
    // The 2D prepares its own textures before the pass that it draws in begins.
    PrGpuGraphPass prepare = prGpuGraphAddWork(graph, "prepare 2D", prepareFrame, draw);
    // Between frames, the half-float texture is left in the fragment-read state. The display shader reads it only in
    // the fragment stage, so no barrier waits on the vertex stage. The drawable holds nothing yet.
    PrGpuGraphTexture drawnInto =
        prGpuGraphImportTexture(graph, into, mapped ? PrGpuAccessFlag_FragmentRead : PrGpuAccessFlag_Discard);
    prGpuGraphLeaveTexture(graph, drawnInto, PrGpuAccessFlag_ColorAttachment);
    PrGpuGraphPassDesc passDesc{
        .name = "2D",
        .viewCount = 1,
        .colorCount = 1,
        .color = {{.texture = drawnInto, .load = PrGpuLoad_Clear, .store = PrGpuStore_Keep}},
        .clearColor = {canvas},
    };
    PrGpuGraphPass pass = prGpuGraphAddPass(graph, &passDesc, renderFrame2d, draw);
    prGpuGraphFollowPass(graph, pass, prepare);
    // lib/draw reads a host's texture in the accesses of shader reads, where the textures stay until they render again.
    for (PrGpuGraphTexture texture : rendered.span()) {
        prGpuGraphUseTexture(graph, pass, texture, PrGpuAccessFlag_ShaderRead);
        prGpuGraphLeaveTexture(graph, texture, PrGpuAccessFlag_ShaderRead);
    }
    prGpuGraphRecord(graph, commands);

    PrGpuSubresources all{};
    if (mapped) {
        prGpuCommandsTextureBarrier(commands, into, all, PrGpuAccessFlag_ColorAttachment, PrGpuAccessFlag_FragmentRead);
        prGpuCommandsTextureBarrier(commands, frame.color, all, PrGpuAccessFlag_Discard,
            PrGpuAccessFlag_ColorAttachment);
        PrGpuSwapChainInfo info = prGpuSwapChainInfo(target.swapChain);
        PrGpuPassDesc shown = prGpuPassDescColor(frame.color, PrGpuLoad_Discard, PrColor{});
        PrGpuPass* encoder = prGpuPassBegin(commands, &shown);
        // Only HDR shows past SDR white.
        float headroom = target.intent == PrGpuSwapChainIntent_Hdr ? display.headroom : 1;
        PrDrawDisplayDesc mapping{.target = info.space, .headroom = headroom, .gamut = display.gamut};
        prDrawDisplayDraw(shader, encoder, into, &mapping);
        prGpuPassEnd(encoder);
    }
    prGpuCommandsTextureBarrier(commands, frame.color, all, PrGpuAccessFlag_ColorAttachment, PrGpuAccessFlag_Present);
    prGpuSwapChainPresent(target.swapChain, commands);
    prGpuCommandsSubmit(commands);
}

// ---------------------------------------------------------------------------------------------------------------------
// GPU views

// Returns the GPU view of the window that an embed slot names, or null.
PrStudioWindowGpuView* PR_NULLABLE gpuViewOf(const StudioWindowState* w, uint64_t embed) {
    for (PrStudioWindowGpuView* view : w->gpuViews.span()) {
        if (view->embed == embed)
            return view;
    }
    return nullptr;
}

// Fills the embed slot of a GPU view while the window's frame plays its compositor's (PrLayoutCompositorDesc::embed),
// and not a portal's: renders the view into the frame's graph if it was invalidated or its laid-out size in target
// pixels changed, and draws the texture that it shows over the slot.
void playGpuView(void* PR_NULLABLE context, uint64_t embed, PrLayoutVec extent, PrDrawList* list) {
    PrStudioWindow* w = static_cast<PrStudioWindow*>(context);
    if (!w->playingGpuViews)
        return;
    PrStudioWindowGpuView* view = gpuViewOf(w, embed);
    PrVec2 size = prLayoutVecToPx(extent);
    PrUVec2 pixels{uint32_t(prF32Ceil(size.x * w->pixelRatio)), uint32_t(prF32Ceil(size.y * w->pixelRatio))};
    if (view == nullptr || pixels.x == 0 || pixels.y == 0)
        return;
    PrGpuDevice* device = w->studio->device;
    if (view->invalid || view->extent.x != pixels.x || view->extent.y != pixels.y || view->shown.texture.id == 0) {
        PrStudioWindowRender render{
            .device = device,
            .graph = w->target.graph,
            .extent = pixels,
            .app = w->studio,
            .headroom = w->headroom,
        };
        PrStudioWindowGpuOutput output = view->render(view->context, &render);
        PrGpuGraphTexture rendered = output.texture;
        view->invalid = false;
        view->extent = pixels;
        PrGpuTexture texture = prGpuGraphTexture(w->target.graph, rendered);
        prGpuTextureRetain(device, texture);
        prGpuTextureRelease(device, view->shown.texture);
        view->shown = PrTexture{.texture = texture, .alpha = output.alpha};
        if (rendered.id != 0)
            w->rendered.push(rendered);
    }
    if (view->shown.texture.id == 0)
        return;
    PrUVec2 texels = prGpuTextureExtent(device, view->shown.texture);
    PrRect whole{0, 0, float(texels.x), float(texels.y)};
    PrRect box{0, 0, size.x, size.y};
    PrDrawSource source = prDrawSourceTexture(view->shown, texels, whole);
    PrDrawBrush brush = prDrawBrushImage(source, box, PrDrawSampling_Linear);
    prDrawListRect(list, box, {.brush = &brush});
}

// ---------------------------------------------------------------------------------------------------------------------
// Portals

// Returns the platform window that shows `viewport` of the window's context, or null if none does.
PrAppWindow* PR_NULLABLE windowOfViewport(const StudioWindowState* w, PrUiViewport viewport) {
    if (viewport == kPrUiViewportMain)
        return w->appWindow;
    for (uint32_t i = 0; i < w->portals.count; ++i) {
        if (w->portals.data[i]->info.viewport == viewport)
            return w->portals.data[i]->appWindow;
    }
    return nullptr;
}

// Returns the platform window of a portal of the window's context (PrUiHost).
PrAppWindow* PR_NULLABLE portalWindow(void* PR_NULLABLE context, PrUiViewport viewport) {
    return windowOfViewport(static_cast<const StudioWindowState*>(context), viewport);
}

// Returns the extent of the work area of the display that shows the window, in px, or zero if the platform does not
// report it.
PrVec2 workExtentOf(const PrStudioWindow* w) {
    PrAppDisplayPosition at{};
    PrAppDisplayInfo display{};
    if (!prAppWindowPosition(w->appWindow, &at) || !prAppDisplayInfoFromId(w->studio->app, at.display, &display))
        return PrVec2{};
    return PrVec2{display.workArea.right - display.workArea.left, display.workArea.bottom - display.workArea.top};
}

// Returns the extent of a portal's window, in px, for the portal's extent.
PrUVec2 portalExtentOf(PrVec2 extent) {
    uint32_t x = uint32_t(extent.x + 0.5f);
    uint32_t y = uint32_t(extent.y + 0.5f);
    return PrUVec2{x > 0 ? x : 1, y > 0 ? y : 1};
}

bool samePlacement(const PrAppPopupPlacement& a, const PrAppPopupPlacement& b) {
    return prMemEquals(&a.anchor, &b.anchor, sizeof a.anchor) && a.side == b.side && a.align == b.align &&
        a.adjust == b.adjust && a.offset.x == b.offset.x && a.offset.y == b.offset.y;
}

bool portalOpen(void*, PrAppWindow* window, const PrAppFrame*) {
    prAppWindowRequestFrame(window);
    return true;
}

// Draws the portal's root as the window's compositor shows it.
PrAppOutput portalFrame(void* context, PrAppWindow*, const PrAppFrame* f) {
    StudioWindowPortal* s = static_cast<StudioWindowPortal*>(context);
    StudioWindowState* w = s->window;
    // The portal's window shows the cursor of the window's last frame and answers drags as it does. The window's own
    // output holds the rest, the caret included.
    PrAppOutput output{.cursor = w->output.cursor, .dropOperation = w->output.dropOperation};
    s->cursor = output.cursor;
    s->dropOperation = output.dropOperation;
    if (w->closing)
        return output;
    // A window draws nothing while the device is being created, and the end of the creation asks it for a frame.
    if (!studioAppMakeDevice(w->studio))
        return output;
    if (openTarget(w->studio, &s->target, s->appWindow, w->desc.intent, false) != PrStatus_Ok)
        return output;
    prGpuSwapChainWait(s->target.swapChain);
    s->drawn = prLayoutNodeDrawingRevision(w->tree, s->info.root);
    // The window's compositor presents the portal's root as a content of its own, for the portal's viewport, in px. A
    // portal's window draws no GPU view.
    prGpuGraphBegin(s->target.graph);
    float ratio = f->display.pixelRatio;
    prDrawListClear(s->list);
    prDrawListPushTransformAffine2(s->list, prAffine2Scale(PrVec2{ratio, ratio}));
    prLayoutCompositorPlay(w->compositor, s->info.viewport, s->list);
    prDrawListPopTransform(s->list);
    PrUVec2 extent{uint32_t(f->extent.x * ratio + 0.5f), uint32_t(f->extent.y * ratio + 0.5f)};
    if (extent.x != 0 && extent.y != 0)
        render(w->studio, s->target, s->list, extent, PrColor{0, 0, 0, 1}, f->display, RawArray<PrGpuGraphTexture>{});
    return output;
}

// Gives the event to the window's context in the portal's viewport, and asks the window for the frame that routes it.
// The portal closes when its widget's state closes it, so a request to close it is not taken.
void portalEvent(void* context, PrAppWindow*, const PrAppEvent* e) {
    StudioWindowPortal* s = static_cast<StudioWindowPortal*>(context);
    StudioWindowState* w = s->window;
    if (w->closing || e->kind == PrAppEventKind_CloseRequested)
        return;
    if (w->firstEvent.ticks == 0)
        w->firstEvent = prTimePerfNow();
    prUiPushEvent(w->ui, s->info.viewport, e);
    prAppWindowRequestFrame(w->appWindow);
}

// Closes the portal's window and frees it.
void destroyPortal(PrStudioWindow* w, uint32_t index) {
    StudioWindowPortal* s = w->portals.data[index];
    studioWindowTargetClose(w->studio, &s->target);
    prAppWindowDestroy(s->appWindow);
    prDrawListRelease(s->list);
    prMemoryFree(s);
    w->portals.erase(index);
}

// Returns the window of the portal of `viewport`, or null.
StudioWindowPortal* PR_NULLABLE portalOf(PrStudioWindow* w, PrUiViewport viewport) {
    for (uint32_t i = 0; i < w->portals.count; ++i) {
        if (w->portals.data[i]->info.viewport == viewport)
            return w->portals.data[i];
    }
    return nullptr;
}

// Opens a window for the portal that `info` reports, against its parent's window. Returns null if the platform opens
// none.
StudioWindowPortal* PR_NULLABLE openPortal(PrStudioWindow* w, const PrUiViewportInfo& info, PrAppWindow* parent) {
    StudioWindowPortal* s = allocZeroed<StudioWindowPortal>();
    s->window = w;
    s->info = info;
    s->list = prDrawListCreate();
    bool dialog = info.kind == PrUiPortalKind_Dialog;
    PrAppWindowDesc desc{
        .extent = portalExtentOf(info.extent),
        .role = PrAppWindowRole(dialog ? PrAppWindowRole_Dialog : PrAppWindowRole_Popup),
        .parent = parent,
        .modal = info.modal,
        .decoration = PrAppWindowDecoration_None,
        .pointerPassthrough = info.passthrough,
        .placement = PrAppWindowPlacement(dialog ? PrAppWindowPlacement_Center : PrAppWindowPlacement_Default),
        .popup = info.placement,
        .handler = {.context = s, .open = portalOpen, .frame = portalFrame, .event = portalEvent},
    };
    if (prAppWindowCreate(w->studio->app, &desc, &s->appWindow) != PrStatus_Ok) {
        prDrawListRelease(s->list);
        prMemoryFree(s);
        return nullptr;
    }
    w->portals.push(s);
    return s;
}

// Matches the portals' windows to what the context reported at the frame: closes the windows of the portals that are
// gone or that changed kind, and of those whose parent's window closes, opens a window for each new portal, and moves
// and resizes the others. A portal's window draws again if it is new, or if its root's drawing, the cursor or the drop
// answer changed.
void showPortals(PrStudioWindow* w) {
    uint32_t count = prUiViewports(w->ui, nullptr, 0);
    w->viewports.resize(count);
    prUiViewports(w->ui, w->viewports.data, count);
    // A portal comes after its parent, so that the parent's window is decided first.
    RawArray<PrUiViewport> kept;
    for (uint32_t i = 0; i < count; ++i) {
        const PrUiViewportInfo& info = w->viewports.data[i];
        StudioWindowPortal* s = portalOf(w, info.viewport);
        bool parentKept = info.parent == kPrUiViewportMain;
        for (uint32_t k = 0; k < kept.count && !parentKept; ++k)
            parentKept = kept.data[k] == info.parent;
        if (s != nullptr && parentKept && s->info.kind == info.kind && s->info.modal == info.modal &&
                s->info.passthrough == info.passthrough)
            kept.push(info.viewport);
    }
    for (uint32_t i = w->portals.count; i-- > 0;) {
        bool listed = false;
        for (uint32_t k = 0; k < kept.count && !listed; ++k)
            listed = kept.data[k] == w->portals.data[i]->info.viewport;
        if (!listed)
            destroyPortal(w, i);
    }
    kept.reset();
    for (uint32_t i = 0; i < count; ++i) {
        const PrUiViewportInfo& info = w->viewports.data[i];
        if (info.extent.x <= 0 || info.extent.y <= 0)
            continue;
        StudioWindowPortal* s = portalOf(w, info.viewport);
        if (s == nullptr) {
            PrAppWindow* parent = windowOfViewport(w, info.parent);
            s = parent != nullptr ? openPortal(w, info, parent) : nullptr;
            if (s != nullptr)
                prAppWindowRequestFrame(s->appWindow);
            continue;
        }
        PrUVec2 extent = portalExtentOf(info.extent);
        PrUVec2 was = portalExtentOf(s->info.extent);
        if (extent.x != was.x || extent.y != was.y)
            prAppWindowSetExtent(s->appWindow, extent);
        if (info.kind == PrUiPortalKind_Popup && !samePlacement(info.placement, s->info.placement))
            prAppWindowSetPopupPlacement(s->appWindow, &info.placement);
        s->info = info;
        bool changed = prLayoutNodeDrawingRevision(w->tree, info.root) != s->drawn ||
            w->output.cursor != s->cursor || w->output.dropOperation != s->dropOperation;
        if (changed)
            prAppWindowRequestFrame(s->appWindow);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Windows

// Frees what the window made apart from its device and its platform window, and the window's state.
void freeWindow(PrStudioWindow* w) {
    prDrawListRelease(w->list);
    w->rendered.reset();
    w->gpuViews.reset();
    w->portals.reset();
    w->viewports.reset();
    prKitDestroy(w->kit);
    prUiDestroy(w->ui);
    prLayoutCompositorDestroy(w->compositor);
    prLayoutTreeDestroy(w->tree);
    prMemoryFree(w);
}

// Closes the window after the application's `close`, and frees it. The portals' windows close first.
void destroyWindow(PrStudioWindow* w) {
    if (w->desc.close != nullptr)
        w->desc.close(w->desc.context, w, w->status);
    while (w->portals.count != 0)
        destroyPortal(w, w->portals.count - 1);
    studioWindowCloseDevice(w);
    prAppWindowDestroy(w->appWindow);
    studioAppWindowClosed(w->studio, w);
    freeWindow(w);
}

// Ends one of the window's callbacks, and closes the window if the callback closed it. The callback uses the window no
// more after this.
void endCallback(PrStudioWindow* w) {
    if (--w->callbacks == 0 && w->closing)
        destroyWindow(w);
}

// Opens the application's window, whose failure closes the window. The window closes through its own close, which calls
// the application's, so it opens as the platform sees it either way. The first frame after the device is ready makes
// the swap chain.
bool open(void* context, PrAppWindow*, const PrAppFrame* first) {
    PrStudioWindow* w = static_cast<PrStudioWindow*>(context);
    ++w->callbacks;
    w->backdrop = first->backdrop;
    if (w->desc.open != nullptr && !w->desc.open(w->desc.context, w)) {
        w->status = PrStatus_InvalidState;
        w->closing = true;
    } else {
        prAppWindowRequestFrame(w->appWindow);
    }
    endCallback(w);
    return true;
}

// Runs the frame's rounds and renders them, and returns what the ui reports.
PrAppOutput renderFrame(PrStudioWindow* w, const PrAppFrame* f) {
    PrTimePerf started = prTimePerfNow();
    w->backdrop = f->backdrop;
    // A capture waits for no display. A frame that cannot take it asks for the next frame unpaced, so that it comes.
    if (w->capturePending)
        prAppWindowRequestUnpacedFrame(w->appWindow);
    // A lost device is created again, with everything on it. A window draws nothing while the device is being created,
    // and the end of the creation asks it for a frame (studioAppMakeDevice). The frame draws from the model, as every
    // frame does.
    if (!studioAppMakeDevice(w->studio)) {
        reportDrawStatus(w, w->studio->deviceStatus);
        return PrAppOutput{};
    }
    PrStatus status = openSwapChain(w);
    reportDrawStatus(w, status);
    if (status != PrStatus_Ok)
        return {};
    // Waiting first lets the frame read the latest input, and then wait for nothing once it is built.
    prGpuSwapChainWait(w->target.swapChain);
    // The window's images realize in the application's cache, which is on the device that the window renders on. If
    // this frame begins a frame of the application, the cache is trimmed before anything in the frame asks it for an
    // image.
    studioAppBeginWindowFrame(w->studio, w, f->time);

    PrKitThemeVariant variant = variantOf(f->preferences.colorScheme);
    PrKitPalette palette = prKitPaletteStudio(variant);
    if (w->desc.palette != nullptr)
        w->desc.palette(w->desc.context, w, &f->preferences, &palette);
    if (!prMemEquals(&palette, &w->kit->theme.palette, sizeof palette)) {
        PrKitTheme theme = prKitThemeStudio(variant, w->studio->desc.fonts);
        theme.paths = w->studio->paths;
        theme.palette = palette;
        prKitSetTheme(w->kit, &theme);
    }
    if (w->desc.beginFrame != nullptr)
        w->desc.beginFrame(w->desc.context, w, f);
    PrUiFrameDesc desc{
        .time = f->time,
        .delta = f->delta,
        .extent = f->extent,
        .maxRounds = 4,
        .portalExtent = workExtentOf(w),
        .display = f->display,
        .preferences = f->preferences,
    };
    w->extent = f->extent;
    w->titleBar = f->titleBar;
    w->safeArea = f->safeArea;
    w->pixelRatio = f->display.pixelRatio;
    w->headroom = f->display.headroom;
    PrTimePerf waited = prTimePerfNow();
    uint32_t rounds = prUiFrame(w->ui, &desc, build, w);
    if (w->desc.laidOut != nullptr && w->desc.laidOut(w->desc.context, w))
        prUiRequestFrame(w->ui);
    PrTimePerf built = prTimePerfNow();

    // The frame committed the tree's scene to the compositor, whose frame records it in target pixels. The pass clears
    // to the canvas's color, so the list leaves the canvas unfilled. Taking the scene paints the roots of the portals'
    // viewports too, which their windows draw.
    prGpuGraphBegin(w->target.graph);
    // The objects that the GPU views share begin their frame once, before any view renders into this frame's graph.
    studioAppDeviceObjectsFrameBegin(w->studio);
    w->rendered.clear();
    PrTimePerf sceneTaken = prTimePerfNow();
    float ratio = f->display.pixelRatio;
    prDrawListClear(w->list);
    // The GPU views render as the compositor plays their slots, at the sizes of this frame's layout, into the frame's
    // graph.
    w->playingGpuViews = true;
    PrColor canvas = prColorFromColor16(prLayoutCompositorPlay(w->compositor, 0, w->list));
    w->playingGpuViews = false;

    PrUVec2 extent{uint32_t(f->extent.x * ratio + 0.5f), uint32_t(f->extent.y * ratio + 0.5f)};
    PrTimePerf played = prTimePerfNow();
    // A frame that takes a capture draws into the swap chain's own texture and is not presented, so another frame
    // follows it.
    bool capturing = w->capturePending && w->capture != nullptr;
    if (capturing) {
        w->capturePending = false;
        prGpuSwapChainRequestCapture(w->target.swapChain, captured, w);
    }
    if (extent.x != 0 && extent.y != 0) {
        PrColor clear{canvas.r * canvas.a, canvas.g * canvas.a, canvas.b * canvas.a, canvas.a};
        render(w->studio, w->target, w->list, extent, clear, f->display, w->rendered);
    }
    if (capturing)
        prAppWindowRequestFrame(w->appWindow);
    if (w->desc.drawn != nullptr)
        w->desc.drawn(w->desc.context, w, w->list, extent, canvas);
    PrAppOutput output = prUiOutput(w->ui);
    // An image that plays shows its next picture at a known time. The window draws a frame then.
    double next = prTextureCacheNextFrame(w->studio->textures);
    if (next != 0 && (output.frameTime == 0 || next < output.frameTime))
        output.frameTime = next;
    w->output = output;
    showPortals(w);
    PrTimePerf end = prTimePerfNow();
    if (w->desc.trace != nullptr) {
        PrStudioWindowFrameTimes times{
            .extent = f->extent,
            .rounds = rounds,
            .total = prTimePerfMilliseconds(started, end),
            .wait = prTimePerfMilliseconds(started, waited),
            .build = prTimePerfMilliseconds(waited, built),
            .scene = prTimePerfMilliseconds(built, sceneTaken),
            .play = prTimePerfMilliseconds(sceneTaken, played),
            .render = prTimePerfMilliseconds(played, end),
            .gap = w->lastFrame.ticks != 0 ? prTimePerfMilliseconds(w->lastFrame, started) : 0,
            .inputWait = w->firstEvent.ticks != 0 ? prTimePerfMilliseconds(w->firstEvent, started) : 0,
        };
        w->desc.trace(w->desc.context, &times);
    }
    w->lastFrame = end;
    w->firstEvent = PrTimePerf{};
    return output;
}

PrAppOutput frame(void* context, PrAppWindow*, const PrAppFrame* f) {
    PrStudioWindow* w = static_cast<PrStudioWindow*>(context);
    ++w->callbacks;
    PrAppOutput output = w->closing ? PrAppOutput{} : renderFrame(w, f);
    endCallback(w);
    return output;
}

// Gives the event to the application, and otherwise to the window's ui. A request to close that the application does
// not take closes the window.
void event(void* context, PrAppWindow*, const PrAppEvent* e) {
    PrStudioWindow* w = static_cast<PrStudioWindow*>(context);
    ++w->callbacks;
    if (w->firstEvent.ticks == 0)
        w->firstEvent = prTimePerfNow();
    bool taken = w->desc.event != nullptr && w->desc.event(w->desc.context, w, e);
    if (!taken && e->kind == PrAppEventKind_CloseRequested)
        w->closing = true;
    else if (!taken)
        prUiPushEvent(w->ui, kPrUiViewportMain, e);
    if (!w->closing)
        prAppWindowRequestFrame(w->appWindow);
    endCallback(w);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrStatus prStudioWindowCreate(PrStudioApp* app, const PrStudioWindowDesc* desc, PrStudioWindow* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PrStudioWindow* w = allocZeroed<PrStudioWindow>();
    w->studio = app;
    w->desc = *desc;
    w->status = PrStatus_Ok;
    w->drawStatus = PrStatus_Ok;
    w->output.cursor = PrAppCursor_Arrow;
    PrLayoutTreeDesc treeDesc{.shaper = app->shaper};
    w->tree = prLayoutTreeCreate(&treeDesc);
    // The window's frames record the compositor's frames, on the system's clock, which the frames' times count. The
    // compositor fills the slots of the window's GPU views as its frames play.
    PrLayoutCompositorDesc compositorDesc{
        .context = w,
        .now = [](void* PR_NULLABLE) { return prTimeMonotonicMilliseconds(); },
        .embed = playGpuView,
        .canvasFilled = true,
    };
    w->compositor = prLayoutCompositorCreate(&compositorDesc);
    PrUiDesc uiDesc{.tree = w->tree, .compositor = w->compositor};
    w->ui = prUiCreate(&uiDesc);
    // The first frame gives the kit its palette.
    PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Dark, app->desc.fonts);
    theme.paths = app->paths;
    w->kit = prKitCreate(w->ui, &theme);
    prKitSetTextures(w->kit, app->textures);
    w->list = prDrawListCreate();
    PrAppWindowDesc windowDesc{
        .title = desc->title,
        .extent = desc->extent,
        .minExtent = desc->minExtent,
        .maxExtent = desc->maxExtent,
        .role = desc->role,
        .parent = desc->parent != nullptr ? desc->parent->appWindow : nullptr,
        .modal = desc->modal,
        .decoration = desc->decoration,
        .backdrop = desc->backdrop,
        .transparent = desc->transparent,
        .hidden = desc->hidden,
        .pointerPassthrough = desc->pointerPassthrough,
        .placement = desc->placement,
        .position = desc->position,
        .popup = desc->popup,
        .handler = {.context = w, .open = open, .frame = frame, .event = event},
    };
    // A window over a backdrop presents alpha, which costs the compositor a blend, so only a transparent window does.
    w->transparent = desc->transparent || desc->backdrop != PrAppWindowBackdrop_Opaque;
    PrStatus status = prAppWindowCreate(app->app, &windowDesc, &w->appWindow);
    if (status != PrStatus_Ok) {
        freeWindow(w);
        return status;
    }
    prUiSetWindow(w->ui, w->appWindow);
    // A Desktop application shows each portal of the window's context, such as a menu or a dialog, in a window of its
    // own. Any other draws them inside the window.
    if (prAppWindowModel(app->app) == PrAppWindowModel_Desktop) {
        PrUiHost host{.window = portalWindow, .context = w};
        prUiSetHost(w->ui, &host);
    }
    app->windows.push(w);
    *out = w;
    return PrStatus_Ok;
}

void prStudioWindowDestroy(PrStudioWindow* PR_NULLABLE window) {
    if (window == nullptr)
        return;
    if (window->callbacks != 0)
        window->closing = true;
    else
        destroyWindow(window);
}

PrStudioWindowGpuView* prStudioWindowGpuViewCreate(PrStudioWindow* window, const PrStudioWindowGpuViewDesc* desc) {
    PrStudioWindowGpuView* view = allocZeroed<PrStudioWindowGpuView>();
    view->window = window;
    view->render = desc->render;
    view->lost = desc->lost;
    view->context = desc->context;
    view->embed = ++window->nextEmbed;
    view->invalid = true;
    window->gpuViews.push(view);
    return view;
}

void prStudioWindowGpuViewDestroy(PrStudioWindowGpuView* PR_NULLABLE view) {
    if (view == nullptr)
        return;
    PrStudioWindow* w = view->window;
    for (uint32_t i = 0; i < w->gpuViews.count; ++i) {
        if (w->gpuViews.data[i] == view)
            w->gpuViews.erase(i);
    }
    if (w->studio->device != nullptr)
        prGpuTextureRelease(w->studio->device, view->shown.texture);
    prMemoryFree(view);
}

uint64_t prStudioWindowGpuViewEmbed(const PrStudioWindowGpuView* view) {
    return view->embed;
}

void prStudioWindowGpuViewInvalidate(PrStudioWindowGpuView* view) {
    view->invalid = true;
    prAppWindowRequestFrame(view->window->appWindow);
}

void prStudioWindowCapture(PrStudioWindow* window, PrStudioWindowCaptureFn capture, void* PR_NULLABLE context) {
    window->capture = capture;
    window->captureContext = context;
    window->capturePending = true;
    prAppWindowRequestUnpacedFrame(window->appWindow);
}

PrStudioApp* prStudioWindowStudioApp(const PrStudioWindow* window) {
    return window->studio;
}

PrApp* prStudioWindowApp(const PrStudioWindow* window) {
    return window->studio->app;
}

PrAppWindow* prStudioWindowAppWindow(const PrStudioWindow* window) {
    return window->appWindow;
}

PrKit* prStudioWindowKit(const PrStudioWindow* window) {
    return window->kit;
}

PrUi* prStudioWindowUi(const PrStudioWindow* window) {
    return window->ui;
}

PrFontSet* prStudioWindowFonts(const PrStudioWindow* window) {
    return window->studio->desc.fonts;
}

PrTextShaper* prStudioWindowShaper(const PrStudioWindow* window) {
    return window->studio->shaper;
}
