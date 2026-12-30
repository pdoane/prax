// prUiTextEdit's styled text, where each style run shows as an inline box and editing, motion, the selection and the
// caret count in the whole text, and its mask of a password.

#include "pr/font_set.h"
#include "pr/layout_frame.h"
#include "pr/layout_query.h"
#include "pr/layout_style.h"
#include "pr/layout_tree.h"
#include "pr/text_edit.h"
#include "pr/ui.h"
#include "pr/ui_text_edit.h"

#include "tools/harness/arimo_font.h"
#include "tools/harness/harness_clock.h"
#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// An edit of a buffer, in a tree over Arimo, with two styles of runs, which each round interns.
struct Styled : ArimoFont {
    PrLayoutTree* tree = nullptr;
    PrLayoutCompositor* compositor = nullptr;
    PrUi* ui = nullptr;
    PrTextEditBuffer* buffer = nullptr;
    PrUndoHistory* history = nullptr;
    static constexpr PrTextEditStyle bold = 1;
    PrLayoutNode control = kPrLayoutNodeNone;
    PrLayoutNode first = kPrLayoutNodeNone;
    double time = 0;                // in milliseconds
    VariableClock clock{&time};     // the clock of the frames and the compositor, which moves only with them
    uint32_t width = 400;

    PrTextDirection direction = PrTextDirection_Ltr;
    PrAppTextInputKind inputKind = PrAppTextInputKind_Text;

    explicit Styled(const char* text, PrTextDirection paragraph = PrTextDirection_Ltr) : direction(paragraph) {
        PrLayoutTreeDesc desc = treeDesc();
        tree = prLayoutTreeCreate(&desc);
        PrLayoutCompositorDesc compositorDesc{.clock = &clock};
        compositor = prLayoutCompositorCreate(&compositorDesc);
        PrUiDesc uiDesc{.tree = tree, .compositor = compositor};
        ui = prUiCreate(&uiDesc);
        buffer = prTextEditBufferCreate(text);
        history = prUndoHistoryCreate();
        prTextEditBufferSetHistory(buffer, history);
    }

    ~Styled() {
        prUiDestroy(ui);
        prLayoutCompositorDestroy(compositor);
        prUndoHistoryDestroy(history);
        prTextEditBufferDestroy(buffer);
        prLayoutTreeDestroy(tree);
    }

    // Returns a record of `display` in 20px text. `margin` makes it a record of its own, as a bold style is.
    PrLayoutStyleIndex style(PrLayoutDisplay display, float margin = 0) {
        PrLayoutBoxStyle box = prLayoutBoxStyleDefault();
        box.display = display;
        box.margin[PrRectSide_Left] = prLayoutLengthPx(margin);
        PrLayoutFontStyle fontStyle = prLayoutFontStyleDefault();
        fontStyle.font = font;
        fontStyle.lineHeight = prLayoutLineHeightPx(40);
        fontStyle.direction = direction;
        PrLayoutStyle record = prLayoutStyleDefault();
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
        record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(tree, &fontStyle);
        return prLayoutStyleIntern(tree, &record);
    }

    void frame() {
        time += 1000.0 / 60;
        PrUiFrameDesc desc{
            .time = prClockNow(&clock),
            .delta = 1000.0 / 60,
            .extent = PrVec2{800, 600},
            .display = prAppDisplayDefault(),
        };
        prUiFrame(ui, &desc, [](void* context, PrUi*, const PrUiRound*) {
            Styled* s = static_cast<Styled*>(context);
            PrLayoutStyleIndex block = s->style(PrLayoutDisplay_Block);
            const PrLayoutStyleIndex styles[] = {s->style(PrLayoutDisplay_Inline), s->style(PrLayoutDisplay_Inline, 1)};
            PrLayoutNode root = prLayoutTreeFrameElement(s->tree, kPrLayoutNodeNone, 0, block);
            s->control = prUiElement(s->ui, root, 0, block, PrUiFlag_Pressable | PrUiFlag_Focusable);
            if (!prUiIsFocused(s->ui, s->control))
                prUiSetFocus(s->ui, s->control);
            PrUiTextEditDesc edit{
                .control = s->control,
                .parent = s->control,
                .buffer = s->buffer,
                .styles = styles,
                .styleCount = 2,
                .flags = PrUiTextEditFlag_Multiline,
                .inputKind = s->inputKind,
            };
            s->first = prUiTextEdit(s->ui, &edit);
        }, this);
    }

    void settle() {
        frame();
        frame();
    }

    void key(PrAppKey key, PrAppModifierFlags modifiers = 0) {
        PrAppEvent down{.kind = PrAppEventKind_KeyDown, .modifiers = modifiers, .keyboard = {.key = key}};
        down.time = prClockNow(&clock);
        prUiPushEvent(ui, kPrUiViewportMain, &down);
        frame();
    }

    void type(const char* text) {
        PrAppEvent event{.kind = PrAppEventKind_Text, .input = {.text = text}};
        event.time = prClockNow(&clock);
        prUiPushEvent(ui, kPrUiViewportMain, &event);
        settle();
    }

    PrUiTextSelection selection() { return prUiTextEditSelection(ui, control); }

    void select(uint32_t anchor, uint32_t caret) {
        prUiTextEditSetSelection(ui, control, PrUiTextSelection{anchor, caret});
        settle();
    }

    String text() {
        PrStringView view = prTextEditBufferText(buffer);
        return String(view);
    }

    // Returns the text of the node after `at` in the control's next run.
    Array<String> shownRuns() {
        Array<String> shown;
        for (PrLayoutNode box = prLayoutNodeFirstChild(tree, control); box != kPrLayoutNodeNone;
                box = prLayoutNodeNextSibling(tree, box)) {
            PrLayoutNode node = prLayoutNodeFirstChild(tree, box);
            PrStringView part = prLayoutNodeText(tree, node);
            shown.push(String(part));
        }
        return shown;
    }
};

using Strings = Array<String>;

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("each style run of a buffer shows as an inline box of its style, with its text") {
    Styled s("hello world");
    prTextEditBufferSetStyle(s.buffer, 6, 11, s.bold);
    s.settle();
    CHECK(s.shownRuns() == Strings({"hello ", "world"}));
    prTextEditBufferSetStyle(s.buffer, 0, 2, s.bold);
    s.settle();
    CHECK(s.shownRuns() == Strings({"he", "llo ", "world"}));
}

TEST_CASE("the arrows count in the whole text across runs, with one press for each place") {
    Styled s("abcdef");
    prTextEditBufferSetStyle(s.buffer, 3, 6, s.bold);
    s.settle();
    s.select(0, 0);
    for (uint32_t expected = 1; expected <= 6; ++expected) {
        s.key(PrAppKey_Right);
        s.frame();
        CHECK(s.selection().caret == expected);
    }
    for (uint32_t expected = 6; expected-- > 0;) {
        s.key(PrAppKey_Left);
        s.frame();
        CHECK(s.selection().caret == expected);
    }
}

TEST_CASE("typing joins the run that it follows, and Backspace across runs removes them as they empty") {
    Styled s("abcdef");
    prTextEditBufferSetStyle(s.buffer, 3, 6, s.bold);
    s.settle();
    s.select(3, 3);
    s.type("x");
    CHECK(s.text() == "abcxdef");
    CHECK(s.shownRuns() == Strings({"abcx", "def"}));
    s.select(7, 7);
    for (uint32_t i = 0; i < 3; ++i) {
        s.key(PrAppKey_Backspace);
        s.frame();
    }
    s.settle();
    CHECK(s.text() == "abcx");
    CHECK(prTextEditBufferStyleRunCount(s.buffer) == 0);
}

TEST_CASE("the selection is a highlight in each run that it reaches") {
    Styled s("abcdef");
    prTextEditBufferSetStyle(s.buffer, 3, 6, s.bold);
    s.settle();
    s.select(1, 5);
    PrLayoutNode firstBox = prLayoutNodeFirstChild(s.tree, s.control);
    PrLayoutNode secondBox = prLayoutNodeNextSibling(s.tree, firstBox);
    PrLayoutHighlight highlight{};
    REQUIRE(prLayoutNodeHighlights(s.tree, prLayoutNodeFirstChild(s.tree, firstBox), &highlight, 1) == 1);
    CHECK(highlight.start == 1);
    CHECK(highlight.end == 3);
    REQUIRE(prLayoutNodeHighlights(s.tree, prLayoutNodeFirstChild(s.tree, secondBox), &highlight, 1) == 1);
    CHECK(highlight.start == 0);
    CHECK(highlight.end == 2);
}

TEST_CASE("a style set through the view shows, undoes, and waits at a caret for the next typing") {
    Styled s("abcdef");
    s.settle();
    s.select(2, 4);
    prTextEditViewSetStyle(prUiTextEditView(s.ui, s.control), s.bold);
    s.settle();
    CHECK(s.shownRuns() == Strings({"ab", "cd", "ef"}));
    CHECK(prUndoHistoryUndo(s.history, prUiTextEditView(s.ui, s.control)));
    s.settle();
    CHECK(prTextEditBufferStyleRunCount(s.buffer) == 0);

    s.select(6, 6);
    prTextEditViewSetStyle(prUiTextEditView(s.ui, s.control), s.bold);
    s.type("x");
    CHECK(s.text() == "abcdefx");
    CHECK(s.shownRuns() == Strings({"abcdef", "x"}));
}

TEST_CASE("a press lands in the run under it, and counts in the whole text") {
    Styled s("abcdef");
    prTextEditBufferSetStyle(s.buffer, 3, 6, s.bold);
    s.settle();
    PrLayoutNode secondBox = prLayoutNodeNextSibling(s.tree, prLayoutNodeFirstChild(s.tree, s.control));
    PrRect box = prLayoutRectToPx(prLayoutNodeBounds(s.tree, secondBox, PrLayoutCoordinates_Viewport));
    PrAppEvent down{.kind = PrAppEventKind_PointerDown, .pointer = {.position = PrVec2{box.right - 1, box.top + 5}}};
    down.time = prClockNow(&s.clock);
    prUiPushEvent(s.ui, kPrUiViewportMain, &down);
    s.frame();
    CHECK(s.selection().caret == 6);
}

TEST_CASE("a finger places the caret as it lifts, and moves nothing until then") {
    Styled s("abcdef");
    s.settle();
    s.select(1, 1);
    PrLayoutNode run = prLayoutNodeFirstChild(s.tree, s.control);
    PrRect box = prLayoutRectToPx(prLayoutNodeBounds(s.tree, run, PrLayoutCoordinates_Viewport));
    PrAppPointerEvent finger{
        .position = PrVec2{box.right - 1, box.top + 5},
        .type = PrAppPointerType_Touch,
        .primary = true,
        .clicks = 1,
    };
    PrAppEvent event{.kind = PrAppEventKind_PointerDown, .time = prClockNow(&s.clock), .pointer = finger};
    prUiPushEvent(s.ui, kPrUiViewportMain, &event);
    s.frame();
    CHECK(s.selection().caret == 1);
    event.kind = PrAppEventKind_PointerUp;
    prUiPushEvent(s.ui, kPrUiViewportMain, &event);
    s.frame();
    CHECK(s.selection().caret == 6);
    CHECK(s.selection().anchor == 6);
}

TEST_CASE("in right-to-left text, Left runs forward across a run boundary, and a selection reaches both runs") {
    // Three Hebrew letters of two bytes each in each run.
    Styled s("\xd7\x90\xd7\x91\xd7\x92\xd7\x93\xd7\x94\xd7\x95", PrTextDirection_Rtl);
    prTextEditBufferSetStyle(s.buffer, 6, 12, s.bold);
    s.settle();
    s.select(0, 0);
    for (uint32_t expected = 2; expected <= 12; expected += 2) {
        s.key(PrAppKey_Left);
        s.frame();
        CHECK(s.selection().caret == expected);
    }
    s.key(PrAppKey_Home);
    s.frame();
    CHECK(s.selection().caret == 0);
    s.key(PrAppKey_End);
    s.frame();
    CHECK(s.selection().caret == 12);
}

TEST_CASE("a password shows a bullet for each code point, and edits and moves in the text") {
    // "a", then e with an acute accent in two bytes, then "b".
    Styled s("a\xc3\xa9" "b");
    s.inputKind = PrAppTextInputKind_Password;
    s.settle();
    PrStringView shown = prLayoutNodeText(s.tree, s.first);
    CHECK(shown == "\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2");
    s.select(4, 4);
    s.key(PrAppKey_Left);
    s.frame();
    CHECK(s.selection().caret == 3);
    s.key(PrAppKey_Left);
    s.frame();
    CHECK(s.selection().caret == 1);
    s.key(PrAppKey_Backspace);
    s.settle();
    CHECK(s.text() == "\xc3\xa9" "b");
    s.type("xy");
    CHECK(s.text() == "xy\xc3\xa9" "b");
    shown = prLayoutNodeText(s.tree, s.first);
    CHECK(shown == "\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2");

    // The mask hides where words end, so a word's deletion reaches the start.
    s.key(PrAppKey_Backspace, PrAppModifierFlag_Alt);
    s.settle();
    CHECK(s.text() == "\xc3\xa9" "b");
}
