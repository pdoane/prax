#include "pr/text_edit_command.h"

#include "pr/text_unit.h"
#include "pr/unicode.h"
#include "pr/unicode_grapheme.h"
#include "pr/utf8.h"

namespace pr_impl {

namespace {

// Returns true if the code point makes its cluster mean one thing only as a whole.
bool bindsCluster(uint32_t codePoint) {
    if ((codePoint >= 0xfe00 && codePoint <= 0xfe0f) || (codePoint >= 0xe0100 && codePoint <= 0xe01ef))
        return true;
    if (codePoint == 0x20e3)
        return true;
    if ((prUnicodeFlags(codePoint) & PrUnicodeFlag_ExtendedPictographic) != 0)
        return true;
    return prUnicodeGraphemeBreak(codePoint) == PrUnicodeGraphemeBreak_RegionalIndicator;
}

// A motion in terms of the line: along it or across the lines.
enum {
    LineAxis_Left,
    LineAxis_Right,
    LineAxis_Previous,
    LineAxis_Next,
};
typedef uint8_t LineAxis;

// The motion along or across the line of each arrow, by PrTextFlow and the order of the arrows in PrTextEditCommand.
constexpr LineAxis kArrowAxes[4][4] = {
    {LineAxis_Left, LineAxis_Right, LineAxis_Previous, LineAxis_Next},
    {LineAxis_Next, LineAxis_Previous, LineAxis_Left, LineAxis_Right},
    {LineAxis_Previous, LineAxis_Next, LineAxis_Left, LineAxis_Right},
    {LineAxis_Previous, LineAxis_Next, LineAxis_Right, LineAxis_Left},
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

uint32_t prTextEditBackspaceStart(PrStringView text, uint32_t at) {
    at = at < text.size ? at : uint32_t(text.size);
    uint32_t cluster = prTextClusterBefore(text, at);
    uint32_t last = cluster;
    for (uint32_t b = cluster; b < at;) {
        uint32_t codePoint = 0;
        size_t size = prWtf8Decode(text, b, &codePoint);
        if (bindsCluster(codePoint))
            return cluster;
        last = b;
        b += uint32_t(size != 0 ? size : 1);
    }
    return last;
}

PrTextEditCommand prTextEditCommandFromKey(const PrAppEvent* event, bool* extend) {
    PrAppModifierFlags modifiers = PrAppModifierFlags(event->modifiers & ~PrAppModifierFlag_CapsLock);
    *extend = (modifiers & PrAppModifierFlag_Shift) != 0;
    bool command = (modifiers & PrAppModifierFlag_Super) != 0;
    bool control = (modifiers & PrAppModifierFlag_Control) != 0;
    bool byWord = (modifiers & (PrAppModifierFlag_Alt | PrAppModifierFlag_Control)) != 0;
    uint32_t group = command ? 2 : byWord ? 1 : 0;
    switch (event->keyboard.key) {
        case PrAppKey_Left: return PrTextEditCommand(PrTextEditCommand_Left + 4 * group);
        case PrAppKey_Right: return PrTextEditCommand(PrTextEditCommand_Right + 4 * group);
        case PrAppKey_Up: return PrTextEditCommand(PrTextEditCommand_Up + 4 * group);
        case PrAppKey_Down: return PrTextEditCommand(PrTextEditCommand_Down + 4 * group);
        case PrAppKey_Home: return command || control ? PrTextEditCommand_TextStart : PrTextEditCommand_LineStart;
        case PrAppKey_End: return command || control ? PrTextEditCommand_TextEnd : PrTextEditCommand_LineEnd;
        case PrAppKey_Backspace: return byWord ? PrTextEditCommand_DeleteWordBefore : PrTextEditCommand_DeleteBackward;
        case PrAppKey_Delete: return byWord ? PrTextEditCommand_DeleteWordAfter : PrTextEditCommand_DeleteForward;
        case PrAppKey_Enter: return PrTextEditCommand_InsertLineBreak;
        default: break;
    }
    if (!command && !control)
        return PrTextEditCommand_None;
    switch (event->keyboard.key) {
        case 'A': return PrTextEditCommand_SelectAll;
        case 'C': return PrTextEditCommand_Copy;
        case 'X': return PrTextEditCommand_Cut;
        case 'V': return PrTextEditCommand_Paste;
        case 'Z': return *extend ? PrTextEditCommand_Redo : PrTextEditCommand_Undo;
        default: return PrTextEditCommand_None;
    }
}

PrTextMotion prTextEditMotionFromCommand(const PrTextGeometry* geometry, PrTextPosition at,
        PrTextEditCommand command, PrTextEditArrowMotion arrowMotion) {
    switch (command) {
        case PrTextEditCommand_LineStart: return PrTextMotion_LineStart;
        case PrTextEditCommand_LineEnd: return PrTextMotion_LineEnd;
        case PrTextEditCommand_TextStart: return PrTextMotion_TextStart;
        case PrTextEditCommand_TextEnd: return PrTextMotion_TextEnd;
        default: break;
    }
    if (command < PrTextEditCommand_Left || command > PrTextEditCommand_EdgeDown)
        return PrTextMotion_None;
    PrTextLine line{};
    PrTextFlow flow = PrTextFlow_HorizontalTb;
    bool rtl = false;
    if (geometry->line(geometry->context, at, PrTextStep_Same, &line)) {
        flow = line.flow;
        rtl = line.direction == PrTextDirection_Rtl;
    }
    uint32_t arrows = command - PrTextEditCommand_Left;
    LineAxis axis = kArrowAxes[flow][arrows % 4];
    if (axis == LineAxis_Previous || axis == LineAxis_Next) {
        if (arrows / 4 == 2)
            return axis == LineAxis_Previous ? PrTextMotion_TextStart : PrTextMotion_TextEnd;
        return axis == LineAxis_Previous ? PrTextMotion_LinePrevious : PrTextMotion_LineNext;
    }
    bool left = axis == LineAxis_Left;
    switch (arrows / 4) {
        case 0: {
            bool forward = left == rtl;
            switch (arrowMotion) {
                case PrTextEditArrowMotion_Visual: return left ? PrTextMotion_Left : PrTextMotion_Right;
                case PrTextEditArrowMotion_LogicalStops:
                    return forward ? PrTextMotion_StopAfter : PrTextMotion_StopBefore;
                default: return forward ? PrTextMotion_ClusterAfter : PrTextMotion_ClusterBefore;
            }
        }
        case 1: return left ? PrTextMotion_WordLeft : PrTextMotion_WordRight;
        default: return left ? PrTextMotion_LineLeft : PrTextMotion_LineRight;
    }
}

PrTextEditSelection prTextEditSelectionMove(const PrTextGeometry* geometry, uint64_t node,
        PrTextEditSelection selection, PrTextMotion motion, PrTextSelectionMove kind) {
    PrTextSelection moved = prTextSelectionMove(geometry, PrTextSelection{
        .anchor = PrTextPosition{node, selection.anchor, PrTextAffinity_Downstream},
        .focus = PrTextPosition{node, selection.caret, selection.affinity},
        .goal = selection.goal,
        .hasGoal = selection.hasGoal,
    }, motion, kind);
    return PrTextEditSelection{
        .anchor = moved.anchor.offset,
        .caret = moved.focus.offset,
        .goal = moved.goal,
        .hasGoal = moved.hasGoal,
        .affinity = moved.focus.affinity,
    };
}
