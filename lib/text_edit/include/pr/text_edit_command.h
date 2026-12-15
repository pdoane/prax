// What an editor does with a key press: the commands of the platform's key bindings, the motions that they ask for
// (pr/text_motion.h), and what they do to an editor's selection. Every editor over a text's bytes shares these, so that
// the keys mean one thing everywhere.

#pragma once

#include "pr/app.h"
#include "pr/string_view.h"
#include "pr/text_edit.h"
#include "pr/text_selection.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Returns where a Backspace at `at` starts to delete: the last code point of the grapheme cluster before it, so that a
// writer can correct a mark or a vowel. A cluster that means one thing only as a whole goes whole: an emoji sequence, a
// flag, a keycap, or a character with a variation selector.
uint32_t prTextEditBackspaceStart(PrStringView text, uint32_t at);

// What a key press asks of the text being edited, by the platform's key bindings.
enum {
    PrTextEditCommand_None,

    // The arrows, as they lie on the screen: what each means depends on how lines lie (prTextEditMotionFromCommand). A
    // plain arrow moves the caret, or collapses the selection. The second group is with the word modifier, and the
    // third is with the modifier that goes to an edge.
    PrTextEditCommand_Left,
    PrTextEditCommand_Right,
    PrTextEditCommand_Up,
    PrTextEditCommand_Down,
    PrTextEditCommand_WordLeft,
    PrTextEditCommand_WordRight,
    PrTextEditCommand_WordUp,
    PrTextEditCommand_WordDown,
    PrTextEditCommand_EdgeLeft,
    PrTextEditCommand_EdgeRight,
    PrTextEditCommand_EdgeUp,
    PrTextEditCommand_EdgeDown,

    PrTextEditCommand_LineStart,         // of the visual line, in the paragraph's direction
    PrTextEditCommand_LineEnd,
    PrTextEditCommand_TextStart,
    PrTextEditCommand_TextEnd,
    PrTextEditCommand_DeleteBackward,    // prTextEditBackspaceStart to the caret
    PrTextEditCommand_DeleteForward,     // the caret to the end of its grapheme cluster
    PrTextEditCommand_DeleteWordBefore,
    PrTextEditCommand_DeleteWordAfter,
    PrTextEditCommand_InsertLineBreak,
    PrTextEditCommand_SelectAll,
    PrTextEditCommand_Copy,
    PrTextEditCommand_Cut,
    PrTextEditCommand_Paste,
    PrTextEditCommand_Undo,
    PrTextEditCommand_Redo,
};
typedef uint8_t PrTextEditCommand;

// Returns the text command of a KeyDown event, and writes whether a motion extends the selection to `extend`.
PrTextEditCommand prTextEditCommandFromKey(const PrAppEvent* event, bool* extend);

// How the arrows along a line move through bidi text. Away from a change of direction, the three are the same.
enum {
    // Through the text in order, one cluster at a time. The arrow that points the way the paragraph runs goes forward,
    // so the caret jumps at a change of direction.
    PrTextEditArrowMotion_Logical,

    // As Logical, with an extra stop where the direction changes, which reaches both of the places that one offset has
    // there.
    PrTextEditArrowMotion_LogicalStops,

    // Along the line as it shows, so the caret never jumps, and the offset runs backward through a run against the
    // paragraph's direction.
    PrTextEditArrowMotion_Visual,
};
typedef uint8_t PrTextEditArrowMotion;

// Returns the motion that `command` asks for at `at`. An arrow runs along the line or between lines as the writing mode
// of the line lays them out, and `arrowMotion` says how it moves along one. Returns None for a command that is not a
// motion.
PrTextMotion prTextEditMotionFromCommand(const PrTextGeometry* geometry, PrTextPosition at, PrTextEditCommand command,
    PrTextEditArrowMotion arrowMotion);

// Returns the selection of the text of `node` after `motion`, as prTextSelectionMove moves a selection of the one node.
PrTextEditSelection prTextEditSelectionMove(const PrTextGeometry* geometry, uint64_t node,
    PrTextEditSelection selection, PrTextMotion motion, PrTextSelectionMove kind);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
