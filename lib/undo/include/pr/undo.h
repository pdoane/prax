// Undo: the history of a document's changes, as steps that can be undone and redone.
//
// A step is the transaction of one gesture or one command: the actions that it recorded, which undo reverts together,
// last first, and redo applies again, first first. A history knows nothing of what its actions change. Each action has
// a type, the functions that revert it, apply it again, fold a later action into it and free it, and a state of the
// type's own, which the history owns once the action is recorded. An action records a change that already happened, so
// the model applies it as it always does, and tells the history how to take it back.
//
// A step may have a label, such as the id of the command that opened it, which a menu shows as Undo Paste. Typing, a
// drag, or an edit gesture of a control (pr/ui.h) records steps without any command.
//
// One document has one history, which every library that edits the document records in, as a text buffer does
// (prTextEditBufferSetHistory). A history is used on one thread.

#pragma once

#include "pr/base.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A history of steps.
typedef struct PrUndoHistory PrUndoHistory;

// Which way an action goes: back to what it found, or forward again to what it made.
enum {
    PrUndoDirection_Undo,
    PrUndoDirection_Redo,
};
typedef uint8_t PrUndoDirection;

// The functions of a type of action, which a history calls with an action's state. A type is usually a constant of the
// library that records the actions.
typedef struct PrUndoActionType {
    // Reverts the action, or applies it again, as `direction` says. `target` is what the caller of prUndoHistoryUndo or
    // prUndoHistoryRedo gave, which the type says what it takes, as a text view takes back the selections of a text
    // edit. The history records nothing while an action applies (prUndoHistoryApplying).
    void (*apply)(void* state, PrUndoDirection direction, void* PR_NULLABLE target);

    // Folds `next`, the state of a later action of this type that a step of its own recorded, into `state`, and returns
    // true, as typing joins the word before it. Returns false to keep them apart. The history frees `next` either way.
    // Null merges nothing.
    bool (*PR_NULLABLE merge)(void* state, void* next);

    // Frees an action's state. Null frees nothing.
    void (*PR_NULLABLE free)(void* state);
} PrUndoActionType;

// Creates an empty history, or frees one with its actions.
PrUndoHistory* prUndoHistoryCreate(void);
void prUndoHistoryDestroy(PrUndoHistory* PR_NULLABLE history);

// Begin and end a transaction: the actions recorded until the matching end are one step. Transactions nest, and the
// outermost makes the step, which takes its label, the id of the command that opened it or empty for none. A step that
// recorded no action is not kept.
void prUndoHistoryBegin(PrUndoHistory* history, PrStringView label);
void prUndoHistoryEnd(PrUndoHistory* history);

// Records an action whose change already happened, of `type` with `state`, which the history owns from then on. Outside
// a transaction, the action is a step of its own, which the type may merge into the last action of the step before it,
// unless that step was undone, redone or ended by prUndoHistoryBreak. Recording drops the steps that would redo. While
// an action applies, recording frees the state and records nothing.
void prUndoHistoryRecord(PrUndoHistory* history, const PrUndoActionType* type, void* state);

// Return true if there is a step to undo, or to redo.
bool prUndoHistoryCanUndo(const PrUndoHistory* history);
bool prUndoHistoryCanRedo(const PrUndoHistory* history);

// Return the label of the step that undo or redo takes, empty if it has none or there is no such step. The label is
// valid until the history changes.
PrStringView prUndoHistoryUndoLabel(const PrUndoHistory* history);
PrStringView prUndoHistoryRedoLabel(const PrUndoHistory* history);

// Reverts or applies again the last step, and gives `target` to its actions. Returns false if there is no such step, or
// a transaction is open.
bool prUndoHistoryUndo(PrUndoHistory* history, void* PR_NULLABLE target);
bool prUndoHistoryRedo(PrUndoHistory* history, void* PR_NULLABLE target);

// Returns true while an action applies, when what changes is the history's own doing, which the model records nowhere.
bool prUndoHistoryApplying(const PrUndoHistory* history);

// Ends the last step for merging, so that the next action starts a step of its own, as moving the caret ends a word.
void prUndoHistoryBreak(PrUndoHistory* history);

// Frees every step, as when the model changes in a way that its actions cannot follow.
void prUndoHistoryClear(PrUndoHistory* history);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
