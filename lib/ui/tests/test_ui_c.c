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

// The clock of the test's compositor, which stands still.
static double stillClock(void* PR_NULLABLE context) {
    (void)context;
    return 0;
}

int prTestUiCApi(void) {
    PrLayoutTreeDesc desc = {.targetPixelRatio = 1};
    PrLayoutTree* tree = prLayoutTreeCreate(&desc);
    PrLayoutCompositorDesc compositorDesc = {.now = stillClock};
    PrLayoutCompositor* compositor = prLayoutCompositorCreate(&compositorDesc);
    PrUiDesc uiDesc = {.tree = tree, .compositor = compositor, .roundLimit = 1};
    PrUi* ui = prUiCreate(&uiDesc);
    PrUiFrameDesc frame = {.time = 1, .extent = {100, 100}, .display = prAppDisplayDefault()};
    uint32_t rounds = prUiFrame(ui, &frame, buildEmpty, NULL);
    // The frame's commit wants the compositor's frame, which shows it.
    int result = rounds != 1 || !prUiOutput(ui).wantsFrame;
    prLayoutCompositorFrame(compositor);
    result = result || prUiOutput(ui).wantsFrame;
    prUiDestroy(ui);
    prLayoutCompositorDestroy(compositor);
    prLayoutTreeDestroy(tree);
    return result;
}
