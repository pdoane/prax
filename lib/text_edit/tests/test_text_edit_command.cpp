// What an editor's keys ask for: the motion of each arrow by the writing mode and direction of its line, Backspace, and
// what motion does to an editor's selection.

#include "pr/text_edit_command.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// A geometry of one line of one stop, in a flow and a direction, which is all that the arrows ask of a line.
struct OneLine {
    PrTextFlow flow;
    PrTextDirection direction;
    PrTextLineStop stop{{1, 0, PrTextAffinity_Downstream}, 0};
    PrTextGeometry geometry{};

    OneLine(PrTextFlow lineFlow, PrTextDirection lineDirection) : flow(lineFlow), direction(lineDirection) {
        geometry = PrTextGeometry{.context = this, .line = line, .nodeText = text};
    }

    PrTextPosition at() const { return stop.position; }

    static bool line(void* PR_NULLABLE context, PrTextPosition, PrTextStep step, PrTextLine* out) {
        const OneLine& self = *static_cast<const OneLine*>(context);
        if (step != PrTextStep_Same)
            return false;
        *out = PrTextLine{.stops = &self.stop, .stopCount = 1, .flow = self.flow, .direction = self.direction};
        return true;
    }

    static PrStringView text(void* PR_NULLABLE, uint64_t) { return PrStringView{}; }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("an arrow along a line moves as its option says, by the way the paragraph runs") {
    struct Case {
        PrTextDirection direction;
        PrTextEditCommand command;
        PrTextEditArrowMotion arrows;
        PrTextMotion motion;
    };
    const Case cases[] = {
        {PrTextDirection_Ltr, PrTextEditCommand_Right, PrTextEditArrowMotion_Logical, PrTextMotion_ClusterAfter},
        {PrTextDirection_Ltr, PrTextEditCommand_Left, PrTextEditArrowMotion_Logical, PrTextMotion_ClusterBefore},
        {PrTextDirection_Rtl, PrTextEditCommand_Left, PrTextEditArrowMotion_Logical, PrTextMotion_ClusterAfter},
        {PrTextDirection_Rtl, PrTextEditCommand_Right, PrTextEditArrowMotion_Logical, PrTextMotion_ClusterBefore},
        {PrTextDirection_Rtl, PrTextEditCommand_Left, PrTextEditArrowMotion_LogicalStops, PrTextMotion_StopAfter},
        {PrTextDirection_Ltr, PrTextEditCommand_Left, PrTextEditArrowMotion_LogicalStops, PrTextMotion_StopBefore},
        {PrTextDirection_Rtl, PrTextEditCommand_Left, PrTextEditArrowMotion_Visual, PrTextMotion_Left},
        {PrTextDirection_Ltr, PrTextEditCommand_Right, PrTextEditArrowMotion_Visual, PrTextMotion_Right},
    };
    for (const Case& c : cases) {
        OneLine line(PrTextFlow_HorizontalTb, c.direction);
        CHECK(prTextEditMotionFromCommand(&line.geometry, line.at(), c.command, c.arrows) == c.motion);
    }
}

TEST_CASE("an arrow means what the writing mode makes it") {
    struct Case {
        PrTextFlow flow;
        PrTextEditCommand command;
        PrTextMotion motion;
    };
    const Case cases[] = {
        {PrTextFlow_HorizontalTb, PrTextEditCommand_Left, PrTextMotion_Left},
        {PrTextFlow_HorizontalTb, PrTextEditCommand_Down, PrTextMotion_LineNext},
        {PrTextFlow_HorizontalTb, PrTextEditCommand_EdgeUp, PrTextMotion_TextStart},
        {PrTextFlow_VerticalRl, PrTextEditCommand_Down, PrTextMotion_Right},
        {PrTextFlow_VerticalRl, PrTextEditCommand_Left, PrTextMotion_LineNext},
        {PrTextFlow_VerticalRl, PrTextEditCommand_Right, PrTextMotion_LinePrevious},
        {PrTextFlow_VerticalRl, PrTextEditCommand_WordDown, PrTextMotion_WordRight},
        {PrTextFlow_VerticalRl, PrTextEditCommand_EdgeUp, PrTextMotion_LineLeft},
        {PrTextFlow_VerticalRl, PrTextEditCommand_EdgeLeft, PrTextMotion_TextEnd},
        {PrTextFlow_VerticalLr, PrTextEditCommand_Right, PrTextMotion_LineNext},
        {PrTextFlow_SidewaysLr, PrTextEditCommand_Up, PrTextMotion_Right},
        {PrTextFlow_SidewaysLr, PrTextEditCommand_Right, PrTextMotion_LineNext},
    };
    for (const Case& c : cases) {
        CAPTURE(uint32_t(c.flow));
        CAPTURE(uint32_t(c.command));
        OneLine line(c.flow, PrTextDirection_Ltr);
        CHECK(prTextEditMotionFromCommand(&line.geometry, line.at(), c.command, PrTextEditArrowMotion_Visual) == c.motion);
    }
}

TEST_CASE("Backspace takes one code point, and a sequence that means one thing whole") {
    struct Case {
        const char* name;
        const char* text;
        uint32_t expected;
    };
    const Case cases[] = {
        {"latin with a mark", "e\xcc\x81", 1},
        {"hebrew with a point", "\xd7\xa9\xd6\xb8", 2},
        {"arabic with a mark", "\xd8\xa8\xd9\x8e", 2},
        {"syriac with a mark", "\xdc\x90\xdc\xb2", 2},
        {"thai with two marks", "\xe0\xb8\x97\xe0\xb8\xb5\xe0\xb9\x88", 6},
        {"devanagari conjunct", "\xe0\xa4\x95\xe0\xa5\x8d\xe0\xa4\x95", 6},
        {"balinese with a vowel", "\xe1\xac\x93\xe1\xac\xb8", 3},
        {"hangul jamo", "\xe1\x84\x92\xe1\x85\xa1\xe1\x86\xab", 6},
        {"han", "\xe6\x97\xa5", 0},
        {"han with a variation selector", "\xe8\x91\x9b\xf3\xa0\x84\x80", 0},
        {"emoji with a selector", "\xe2\x9d\xa4\xef\xb8\x8f", 0},
        {"emoji with a skin tone", "\xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd", 0},
        {"an emoji sequence", "\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x92\xbb", 0},
        {"a flag", "\xf0\x9f\x87\xaf\xf0\x9f\x87\xb5", 0},
        {"a keycap", "1\xef\xb8\x8f\xe2\x83\xa3", 0},
    };
    for (const Case& c : cases) {
        INFO(c.name);
        PrStringView text = c.text;
        CHECK(prTextEditBackspaceStart(text, uint32_t(text.size)) == c.expected);
    }
}

TEST_CASE("a selection collapses toward the side that the motion goes") {
    PrStringView text = "abcdef";
    PrTextGeometry ltr = prTextGeometryFromText(text, 1, PrTextDirection_Ltr);
    PrTextGeometry rtl = prTextGeometryFromText(text, 1, PrTextDirection_Rtl);
    PrTextEditSelection s{.anchor = 1, .caret = 4};
    CHECK(prTextEditSelectionMove(&ltr, 1, s, PrTextMotion_Left, PrTextSelectionMove_Collapse).caret == 1);
    CHECK(prTextEditSelectionMove(&ltr, 1, s, PrTextMotion_Right, PrTextSelectionMove_Collapse).caret == 4);
    CHECK(prTextEditSelectionMove(&rtl, 1, s, PrTextMotion_Left, PrTextSelectionMove_Collapse).caret == 4);
    PrTextEditSelection extended = prTextEditSelectionMove(&ltr, 1, s, PrTextMotion_Right, PrTextSelectionMove_Extend);
    CHECK(extended.anchor == 1);
    CHECK(extended.caret == 5);
    prTextGeometryReset(&ltr);
    prTextGeometryReset(&rtl);
}

TEST_CASE("a collapsing motion between lines moves from the end of the selection that it goes toward") {
    PrStringView text = "abc\ndef\nghi";
    PrTextGeometry g = prTextGeometryFromText(text, 1, PrTextDirection_Ltr);
    PrTextEditSelection s{.anchor = 1, .caret = 5};
    CHECK(prTextEditSelectionMove(&g, 1, s, PrTextMotion_LineNext, PrTextSelectionMove_Collapse).caret == 9);
    CHECK(prTextEditSelectionMove(&g, 1, s, PrTextMotion_LinePrevious, PrTextSelectionMove_Collapse).caret == 0);
    prTextGeometryReset(&g);
}
