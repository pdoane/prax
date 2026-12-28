// The selection of the elements' text: where the user may select, what presses and drags select, what the keys do with
// it, how it shows, and how a window's semantic tree holds it.

#include "pr/app_keymap.h"
#include "pr/font.h"
#include "pr/font_set.h"
#include "pr/layout_query.h"
#include "pr/semantic.h"
#include "pr/text_font.h"
#include "pr/ui_element.h"
#include "pr/ui_text_edit.h"

#include "tools/harness/arimo_font.h"
#include "tools/harness/test_files.h"
#include "tools/harness/ui_fixture.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// A context whose tree sets text in Arimo, with a builder of elements.
struct SelectionFixture : ArimoFont, UiFixture {
    UiBuilder builder{{.ui = ui}};

    SelectionFixture() : UiFixture(treeDesc()) {}

    // Returns the text node of an element that shows text.
    PrLayoutNode textOf(PrLayoutNode element) { return prLayoutNodeLastChild(tree, element); }

    // Returns a point just after the start of the cluster at `offset` of a text node, nearest that offset, in px of the
    // viewport.
    PrVec2 at(PrLayoutNode text, uint32_t offset) {
        PrLayoutRect box{};
        REQUIRE(prLayoutNodeTextRangeBoxes(tree, text, offset, offset + 1, PrLayoutCoordinates_Viewport, &box, 1) != 0);
        PrRect rect = prLayoutRectToPx(box);
        return PrVec2{rect.left + 1, (rect.top + rect.bottom) / 2};
    }

    String selected() {
        PrRawString text = prUiSelectionText(ui);
        String result(prRawStringView(&text));
        prRawStringReset(&text);
        return result;
    }

    // Drags from the cluster at `from` of `start` to that at `to` of `end`, and shows the result.
    void drag(PrLayoutNode start, uint32_t from, PrLayoutNode end, uint32_t to) {
        PrVec2 a = at(start, from);
        PrVec2 b = at(end, to);
        down(a.x, a.y);
        frame();
        move(b.x, b.y);
        frame();
        up(b.x, b.y);
        frame();
    }

    void pressAt(PrVec2 point, uint32_t clicks = 1, PrAppModifierFlags modifiers = 0) {
        push(PrAppEvent{
            .kind = PrAppEventKind_PointerDown,
            .modifiers = modifiers,
            .pointer = {.position = point, .button = 0, .clicks = clicks},
        });
        push(PrAppEvent{.kind = PrAppEventKind_PointerUp, .modifiers = modifiers, .pointer = {.position = point}});
        frame();
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("text is selectable only where an element allows it, and a drag selects from the press to the pointer") {
    SelectionFixture f;
    PrLayoutNode quote = kPrLayoutNodeNone;
    PrLayoutNode plain = kPrLayoutNodeNone;
    f.build = [&] {
        quote = f.builder.div(f.root).selectText().text("Hello world");
        plain = f.builder.div(f.root).text("Plain text");
    };
    f.frame();
    PrLayoutNode hello = f.textOf(quote);
    // A drag in text that no element allows selects nothing.
    f.drag(f.textOf(plain), 0, f.textOf(plain), 4);
    PrUiSelection selection{};
    CHECK_FALSE(prUiSelection(f.ui, &selection));

    f.drag(hello, 1, hello, 7);
    REQUIRE(prUiSelection(f.ui, &selection));
    CHECK(selection.anchor.node == hello);
    CHECK(selection.focus.node == hello);
    CHECK(f.selected() == "ello w");
    // The selected text shows on the selection's background.
    PrLayoutHighlight highlight{};
    REQUIRE(prLayoutNodeHighlights(f.tree, hello, &highlight, 1) == 1);
    CHECK(highlight.start == 1);
    CHECK(highlight.end == 7);

    // A drag backward ends before where it began.
    f.drag(hello, 7, hello, 1);
    REQUIRE(prUiSelection(f.ui, &selection));
    CHECK(selection.anchor.offset > selection.focus.offset);
    CHECK(f.selected() == "ello w");

    // A press beside any selectable text ends the selection, and its highlight goes with it.
    PrVec2 beside = f.at(f.textOf(plain), 2);
    f.pressAt(beside);
    CHECK_FALSE(prUiSelection(f.ui, &selection));
    CHECK(prLayoutNodeHighlights(f.tree, hello, nullptr, 0) == 0);
}

TEST_CASE("the pointer over selectable text is the text cursor, unless a node asks for another or presses it") {
    SelectionFixture f;
    PrLayoutNode quote = kPrLayoutNodeNone;
    PrLayoutNode plain = kPrLayoutNodeNone;
    PrLayoutNode link = kPrLayoutNodeNone;
    PrLayoutNode button = kPrLayoutNodeNone;
    f.build = [&] {
        UiElement page = f.builder.div(f.root).selectText();
        quote = f.builder.div(page).text("Hello world");
        link = f.builder.div(page).cursorPointer().text("A link");
        button = f.builder.div(page).pressable().text("Press");
        plain = f.builder.div(f.root).text("Plain text");
    };
    f.frame();
    auto cursorAt = [&](PrLayoutNode element) {
        PrVec2 point = f.at(f.textOf(element), 2);
        f.move(point.x, point.y);
        f.frame();
        return prUiOutput(f.ui).cursor;
    };
    CHECK(cursorAt(quote) == PrAppCursor_Text);
    CHECK(cursorAt(plain) == PrAppCursor_Arrow);
    CHECK(cursorAt(link) == PrAppCursor_Hand);
    CHECK(cursorAt(button) == PrAppCursor_Arrow);
    // A drag of the selection keeps the text cursor beside the text.
    PrVec2 start = f.at(f.textOf(quote), 1);
    f.down(start.x, start.y);
    f.frame();
    f.move(start.x, 500);
    f.frame();
    CHECK(prUiOutput(f.ui).cursor == PrAppCursor_Text);
    f.up(start.x, 500);
    f.frame();
    CHECK(prUiOutput(f.ui).cursor == PrAppCursor_Arrow);
}

TEST_CASE("two presses select a word, three a paragraph across its text nodes, and Shift extends to the press") {
    SelectionFixture f;
    PrLayoutNode first = kPrLayoutNodeNone;
    PrLayoutNode next = kPrLayoutNodeNone;
    f.build = [&] {
        UiElement text = f.builder.div(f.root).selectText();
        first = f.builder.span(text).text("Hello there ");
        f.builder.span(text).text("world");
        next = f.builder.div(f.root).selectText().text("Next block");
    };
    f.frame();
    PrLayoutNode there = f.textOf(first);
    f.pressAt(f.at(there, 8), 2);
    CHECK(f.selected() == "there");
    f.pressAt(f.at(there, 2), 3);
    CHECK(f.selected() == "Hello there world");

    f.pressAt(f.at(there, 0));
    f.pressAt(f.at(f.textOf(next), 4), 1, PrAppModifierFlag_Shift);
    CHECK(f.selected() == "Hello there world\nNext");
}

TEST_CASE("a press in text that an element selects all of selects all of its text, and the colors are inherited") {
    SelectionFixture f;
    PrLayoutNode code = kPrLayoutNodeNone;
    constexpr PrColor kSelection{1, 0.5f, 0, 0.5f};
    f.build = [&] {
        UiElement page = f.builder.div(f.root).selectText().selectionColor(kSelection);
        code = f.builder.div(page).selectAll().text("npm install prax");
    };
    f.frame();
    PrLayoutNode text = f.textOf(code);
    f.pressAt(f.at(text, 5));
    CHECK(f.selected() == "npm install prax");
    PrLayoutHighlight highlight{};
    REQUIRE(prLayoutNodeHighlights(f.tree, text, &highlight, 1) == 1);
    PrColor color = prColorFromColor16(highlight.background);
    CHECK(color.r == 1);
    CHECK(color.g == 0.5f);
}

TEST_CASE("the select-all key with no focus selects the viewport's selectable text, and a press on a node keeps it") {
    SelectionFixture f;
    PrLayoutNode button = kPrLayoutNodeNone;
    bool clicked = false;
    f.build = [&] {
        f.builder.div(f.root).selectText().text("One");
        f.builder.div(f.root).text("Chrome");
        f.builder.div(f.root).selectText().text("Two");
        UiElement b = f.builder.div(f.root).w(40).h(20).pressable();
        button = b;
        clicked = clicked || b.clicked();
    };
    f.frame();
    f.key('A', kPrAppPrimaryModifier);
    f.frame();
    CHECK(f.selected() == "One\nTwo");
    PrRect bounds = prLayoutRectToPx(prLayoutNodeBounds(f.tree, button, PrLayoutCoordinates_Viewport));
    f.pressAt(PrVec2{bounds.left + 5, bounds.top + 5});
    CHECK(clicked);
    CHECK(f.selected() == "One\nTwo");
}

TEST_CASE("a window's semantic tree holds the selection of the elements' text, or of the focused input's") {
    SelectionFixture f;
    PrLayoutNode quote = kPrLayoutNodeNone;
    PrLayoutNode field = kPrLayoutNodeNone;
    String value = "draft";
    bool focus = false;
    f.build = [&] {
        quote = f.builder.div(f.root).selectText().text("Hello world");
        PrSemanticNodeDesc box = prSemanticNodeDescDefault(PrSemanticRole_Textbox);
        box.value = value;
        UiElement input = f.builder.div(f.root).w(200).h(30).semantics(box);
        if (focus)
            input.takeFocus();
        field = input;
        PrStringView changed{};
        if (input.edit({.value = value}, &changed))
            value = changed;
    };
    f.frame();
    PrLayoutNode hello = f.textOf(quote);
    f.drag(hello, 6, hello, 10);
    auto outline = [&] {
        PrSemanticTree* tree = prSemanticTreeCreate(nullptr);
        prUiSemanticAppend(f.ui, kPrUiViewportMain, tree, kPrSemanticRoot);
        PrSemanticSelection selection{};
        String text;
        if (prSemanticTreeSelection(tree, &selection)) {
            PrRawString out = prRawStringEmpty();
            prSemanticTextPointFormat(tree, selection.anchor, &out);
            prRawStringAppend(&out, "..");
            prSemanticTextPointFormat(tree, selection.focus, &out);
            prRawStringAppend(&out, " ");
            prRawStringAppend(&out, selection.text);
            text = prRawStringView(&out);
            prRawStringReset(&out);
        }
        prSemanticTreeDestroy(tree);
        return text;
    };
    CHECK(outline() == format("{}+6..{}+10 worl", prUiSemanticId(f.ui, hello), prUiSemanticId(f.ui, hello)));

    // The input takes the selection as it takes focus, and the tree holds it in the input's value.
    focus = true;
    f.frame();
    focus = false;
    REQUIRE(prUiIsFocused(f.ui, field));
    prUiTextEditSetSelection(f.ui, field, PrUiTextSelection{1, 4});
    f.frame();
    PrUiSelection selection{};
    CHECK_FALSE(prUiSelection(f.ui, &selection));
    CHECK(outline() == format("{}+1..{}+4 raf", prUiSemanticId(f.ui, field), prUiSemanticId(f.ui, field)));
}
