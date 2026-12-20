#include "pr/layout_query.h"
#include "pr/ui.h"
#include "pr/ui_builder.h"
#include "pr/ui_virtual_list.h"

int prTestUiCApi(void);
int prTestUiBuilderCApi(void);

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

// What the builder's test builds with: the builder, the nodes that it checks, and how many times its memo built.
typedef struct BuilderTest {
    PrUiBuilder* builder;
    PrLayoutNode box;
    PrLayoutNode memo;
    int builds;
} BuilderTest;

// A memo of one number, which counts its builds and styles its root from it.
static void buildMemo(void* context, PrUiBuilder* builder, PrLayoutNode root, const void* inputs, void* result) {
    (void)root;
    (void)result;
    BuilderTest* test = (BuilderTest*)context;
    ++test->builds;
    float width = (float)*(const int*)inputs;
    prUiBuilderWidth(builder, prLayoutLengthPx(width));
    prUiBuilderHeight(builder, prLayoutLengthPx(10));
}

static const PrUiBuilderMemoType kMemo = {.build = buildMemo};

// A row of 200 by 50 px holding a box of 40 px, styled by setters and a list of ops, and a memo of 30 px.
static void buildRow(void* context, PrUi* ui, const PrUiRound* round) {
    (void)ui;
    (void)round;
    BuilderTest* test = (BuilderTest*)context;
    PrUiBuilder* b = test->builder;
    prUiBuilderDiv(b, kPrLayoutNodeNone, 0);
    prUiBuilderDisplay(b, PrLayoutDisplay_Flex);
    prUiBuilderWidth(b, prLayoutLengthPx(200));
    prUiBuilderHeight(b, prLayoutLengthPx(50));
    PrLayoutNode row = prUiBuilderOpenElement(b);
    test->box = prUiBuilderDiv(b, row, 1);
    const PrUiOp ops[] = {
        prUiOpWidth(prLayoutLengthPx(40)),
        prUiOpFlexShrink(0),
        prUiOpBackgroundColor(prColorFromHex(0xff0000)),
    };
    prUiBuilderOps(b, ops, 3);
    int width = 30;
    test->memo = prUiBuilderMemo(b, row,
        (PrUiBuilderMemoDesc){.type = &kMemo, .context = test, .inputs = &width, .size = sizeof width, .key = 2});
}

// A builder creates and styles elements from C, and keeps a memo whose inputs hold.
int prTestUiBuilderCApi(void) {
    PrLayoutTreeDesc desc = {.targetPixelRatio = 1};
    PrLayoutTree* tree = prLayoutTreeCreate(&desc);
    PrClock* clock = prClockManualCreate(0, (PrTimeSystem){0});
    PrLayoutCompositorDesc compositorDesc = {.clock = clock};
    PrLayoutCompositor* compositor = prLayoutCompositorCreate(&compositorDesc);
    PrUiDesc uiDesc = {.tree = tree, .compositor = compositor};
    PrUi* ui = prUiCreate(&uiDesc);
    PrUiBuilderDesc builderDesc = prUiBuilderDescDefault(ui);
    BuilderTest test = {.builder = prUiBuilderCreate(&builderDesc)};
    int result = 0;
    for (int frame = 0; frame < 2; ++frame) {
        prClockManualAdvance(clock, 1000);
        PrUiFrameDesc frameDesc = {.time = prClockNow(clock), .extent = {300, 100}, .display = prAppDisplayDefault()};
        prUiFrame(ui, &frameDesc, buildRow, &test);
        prLayoutCompositorFrame(compositor);
        PrLayoutRect box = prLayoutNodeBounds(tree, test.box, PrLayoutCoordinates_Layout);
        PrLayoutRect memo = prLayoutNodeBounds(tree, test.memo, PrLayoutCoordinates_Layout);
        result = result || prLayoutUnitToPx(box.right) - prLayoutUnitToPx(box.left) != 40 ||
            prLayoutUnitToPx(memo.right) - prLayoutUnitToPx(memo.left) != 30;
    }
    // The second frame kept the memo.
    result = result || test.builds != 1;
    prUiBuilderDestroy(test.builder);
    prUiDestroy(ui);
    prLayoutCompositorDestroy(compositor);
    prClockDestroy(clock);
    prLayoutTreeDestroy(tree);
    return result;
}
