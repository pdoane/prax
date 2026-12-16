#include "pr/ui.h"

int prTestUiCApi(void);

// The public header compiles as C, and a context runs a frame of an empty tree.
static void buildEmpty(void* context, PrUi* ui, const PrUiRound* round) {
    (void)context;
    (void)round;
    PrLayoutTree* tree = prUiTree(ui);
    PrLayoutStyle style = prLayoutStyleDefault();
    PrLayoutNode root = prLayoutTreeFrameElement(tree, kPrLayoutNodeNone, 0, prLayoutStyleIntern(tree, &style));
    prUiSetFlags(ui, root, PrUiFlag_Pressable);
}

int prTestUiCApi(void) {
    PrLayoutTreeDesc desc = {.targetPixelRatio = 1};
    PrLayoutTree* tree = prLayoutTreeCreate(&desc);
    // The compositor's clock stands still.
    PrClock* clock = prClockManualCreate(0, (PrTimeSystem){0});
    PrLayoutCompositorDesc compositorDesc = {.clock = clock};
    PrLayoutCompositor* compositor = prLayoutCompositorCreate(&compositorDesc);
    PrUiDesc uiDesc = {.tree = tree, .compositor = compositor, .roundLimit = 1};
    PrUi* ui = prUiCreate(&uiDesc);
    PrUiFrameDesc frame = {.time = prClockNow(clock), .extent = {100, 100}, .display = prAppDisplayDefault()};
    uint32_t rounds = prUiFrame(ui, &frame, buildEmpty, NULL);
    // The frame's commit wants the compositor's frame, which shows it.
    int result = rounds != 1 || !prUiOutput(ui).wantsFrame;
    prLayoutCompositorFrame(compositor);
    result = result || prUiOutput(ui).wantsFrame;
    prUiDestroy(ui);
    prLayoutCompositorDestroy(compositor);
    prLayoutTreeDestroy(tree);
    prClockDestroy(clock);
    return result;
}
