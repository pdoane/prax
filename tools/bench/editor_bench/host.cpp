// The headless host that the editor benchmark measures through (host.h).

#include "tools/bench/editor_bench/host.h"

#include "pr/font_bundle.h"
#include "pr/kit_theme.h"
#include "pr/layout_frame.h"
#include "pr/text_harfbuzz.h"

#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_resources.h"

namespace editor_bench {

using namespace harness;

namespace {

// Declares the round: the root, a panel on the app's background that fills the viewport, and the application's widgets
// under it.
void buildRound(void* context, PrUi*, const PrUiRound*) {
    Host& host = *static_cast<Host*>(context);
    PrKitPanelStyle style{
        .box = {.overflow = PrKitOverflow_Clip, .place = {.width = prKitPercent(100), .height = prKitPercent(100)}},
        .background = PrKitBackground_App,
    };
    PrLayoutNode root = prKitPanel(host.kit, kPrLayoutNodeNone, {}, style);
    if (host.build != nullptr)
        host.build(host.context, host.kit, root);
}

// The time of the hosts' frames, in milliseconds, and the clock that reads it (hostNow).
double gTime = 0;
VariableClock gClock{&gTime};

// Creates the host's tree, context and kit over its fonts and shaper, the kit in `theme`.
void createTree(Host& host, const PrKitTheme& theme) {
    PrLayoutTreeDesc desc{.shaper = host.shaper, .targetPixelRatio = host.display.pixelRatio};
    host.tree = prLayoutTreeCreate(&desc);
    PrLayoutCompositorDesc compositorDesc{.clock = &gClock, .canvasFilled = true};
    host.compositor = prLayoutCompositorCreate(&compositorDesc);
    PrUiDesc uiDesc{.tree = host.tree, .compositor = host.compositor};
    host.ui = prUiCreate(&uiDesc);
    host.kit = prKitCreate(host.ui, &theme);
}

// Destroys what createTree created.
void destroyTree(Host& host) {
    if (host.attached && host.detach != nullptr)
        host.detach(host.context, host);
    host.attached = false;
    prKitDestroy(host.kit);
    prUiDestroy(host.ui);
    prLayoutCompositorDestroy(host.compositor);
    prLayoutTreeDestroy(host.tree);
}

} // namespace

bool hostOpen(Host& host) {
    host.fonts = prFontSetCreate(nullptr);
    PrFontBundle bundle = PrFontBundle_Complete;
    if (prFontBundleInstall(host.fonts, programResources(), &bundle, 1) == 0)
        return false;
    host.shaper = prTextHarfBuzzCreate();
    host.paths = prPathCacheCreate();
    PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Dark, host.fonts);
    theme.paths = host.paths;
    createTree(host, theme);
    host.list = prDrawListCreate();
    return true;
}

void hostClose(Host& host) {
    destroyTree(host);
    prDrawListRelease(host.list);
    prTextShaperDestroy(host.shaper);
    prPathCacheDestroy(host.paths);
    prFontSetDestroy(host.fonts);
    host = Host{};
}

void hostReset(Host& host) {
    PrKitTheme theme = host.kit->theme;
    destroyTree(host);
    createTree(host, theme);
}

PrClockTime hostNow() {
    return prClockNow(&gClock);
}

void hostEvent(Host& host, const PrAppEvent& event) {
    prUiPushEvent(host.ui, kPrUiViewportMain, &event);
}

void hostFrame(Host& host, double delta, PrVec2 extent, const PrAppDisplay& display,
        const PrAppUserPreferences& preferences, uint32_t rounds) {
    host.display = display;
    gTime += delta;
    PrUiFrameDesc desc{
        .time = hostNow(),
        .delta = delta,
        .extent = extent,
        .display = display,
        .preferences = preferences,
    };
    prUiSetRoundLimit(host.ui, rounds);
    if (!host.attached && host.attach != nullptr)
        host.attach(host.context, host);
    host.attached = true;
    host.rounds = prUiFrame(host.ui, &desc, buildRound, &host);
    // Records the scene that the frame committed to the compositor, at the display's pixel ratio.
    prDrawListClear(host.list);
    PrAffine2 target = prAffine2Scale(PrVec2{display.pixelRatio, display.pixelRatio});
    host.canvas = prLayoutCompositorPlay(host.compositor, 0, target, host.list);
}

PrColor hostClearColor(const Host& host) {
    PrColor c = prColorFromColor16(host.canvas);
    return PrColor{c.r * c.a, c.g * c.a, c.b * c.a, c.a};
}

} // namespace editor_bench
