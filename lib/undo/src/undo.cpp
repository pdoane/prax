// Undo (pr/undo.h): two stacks of steps, each step the actions of one transaction.

#include "pr/undo.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"

// C opaque types, which the history's own type extends.
struct PrUndoHistory {};

namespace pr_impl {

namespace {

struct Action {
    const PrUndoActionType* type;
    void* state;
};

// A step: its actions in the order that they were recorded, and its label. A sealed step takes no merge.
struct Step {
    RawArray<Action> actions;
    PrRawString label;
    bool sealed;
};

struct History : PrUndoHistory {
    RawArray<Step> undo;
    RawArray<Step> redo;
    Step open;                      // the actions of the open transaction
    uint32_t depth;                 // the transactions open, nested
    bool applying;
};

void freeAction(const Action& action) {
    if (action.type->free != nullptr)
        action.type->free(action.state);
}

void resetStep(Step& step) {
    for (const Action& action : step.actions)
        freeAction(action);
    step.actions.reset();
    prRawStringReset(&step.label);
    step.sealed = false;
}

void clearSteps(RawArray<Step>& steps) {
    for (Step& step : steps)
        resetStep(step);
    steps.clear();
}

// Keeps a step that recorded actions, on the undo stack.
void keep(History* history, Step& step) {
    if (step.actions.count == 0) {
        resetStep(step);
        return;
    }
    history->undo.push(step);
    step = Step{};
}

// Moves the last step of `from` to `to`, applying its actions in `direction`. The step is sealed, as its actions now
// stand where an earlier gesture left them.
bool moveStep(History* history, RawArray<Step>& from, RawArray<Step>& to, PrUndoDirection direction, void* PR_NULLABLE target) {
    if (from.count == 0 || history->depth != 0)
        return false;
    Step step = from.last();
    from.pop();
    history->applying = true;
    if (direction == PrUndoDirection_Undo) {
        for (uint32_t i = step.actions.count; i-- > 0;)
            step.actions.data[i].type->apply(step.actions.data[i].state, direction, target);
    } else {
        for (const Action& action : step.actions)
            action.type->apply(action.state, direction, target);
    }
    history->applying = false;
    step.sealed = true;
    to.push(step);
    return true;
}

PrStringView labelOf(const RawArray<Step>& steps) {
    if (steps.count == 0 || prRawStringIsNull(&steps.last().label))
        return "";
    return prRawStringView(&steps.last().label);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrUndoHistory* prUndoHistoryCreate(void) {
    History* history = allocZeroed<History>();
    history->open.label = prRawStringNull();
    return history;
}

void prUndoHistoryDestroy(PrUndoHistory* PR_NULLABLE history) {
    if (history == nullptr)
        return;
    History* state = static_cast<History*>(history);
    clearSteps(state->undo);
    clearSteps(state->redo);
    resetStep(state->open);
    state->undo.reset();
    state->redo.reset();
    prMemoryFree(state);
}

void prUndoHistoryBegin(PrUndoHistory* history, PrStringView label) {
    History* state = static_cast<History*>(history);
    if (state->depth++ == 0) {
        resetStep(state->open);
        state->open.label = label.size != 0 ? prRawStringCopy(label) : prRawStringNull();
    }
}

void prUndoHistoryEnd(PrUndoHistory* history) {
    History* state = static_cast<History*>(history);
    PR_ASSERT(state->depth != 0);
    if (--state->depth == 0)
        keep(state, state->open);
}

void prUndoHistoryRecord(PrUndoHistory* history, const PrUndoActionType* type, void* state) {
    History* h = static_cast<History*>(history);
    Action action{type, state};
    if (h->applying) {
        freeAction(action);
        return;
    }
    clearSteps(h->redo);
    if (h->depth != 0) {
        h->open.actions.push(action);
        return;
    }
    // A step of its own may join the last action of the step before it.
    if (h->undo.count != 0 && !h->undo.last().sealed && type->merge != nullptr) {
        Action& last = h->undo.last().actions.last();
        if (last.type == type && type->merge(last.state, state)) {
            freeAction(action);
            return;
        }
    }
    Step step{};
    step.label = prRawStringNull();
    step.actions.push(action);
    keep(h, step);
}

bool prUndoHistoryCanUndo(const PrUndoHistory* history) {
    return static_cast<const History*>(history)->undo.count != 0;
}

bool prUndoHistoryCanRedo(const PrUndoHistory* history) {
    return static_cast<const History*>(history)->redo.count != 0;
}

PrStringView prUndoHistoryUndoLabel(const PrUndoHistory* history) {
    return labelOf(static_cast<const History*>(history)->undo);
}

PrStringView prUndoHistoryRedoLabel(const PrUndoHistory* history) {
    return labelOf(static_cast<const History*>(history)->redo);
}

bool prUndoHistoryUndo(PrUndoHistory* history, void* PR_NULLABLE target) {
    History* state = static_cast<History*>(history);
    return moveStep(state, state->undo, state->redo, PrUndoDirection_Undo, target);
}

bool prUndoHistoryRedo(PrUndoHistory* history, void* PR_NULLABLE target) {
    History* state = static_cast<History*>(history);
    return moveStep(state, state->redo, state->undo, PrUndoDirection_Redo, target);
}

bool prUndoHistoryApplying(const PrUndoHistory* history) {
    return static_cast<const History*>(history)->applying;
}

void prUndoHistoryBreak(PrUndoHistory* history) {
    History* state = static_cast<History*>(history);
    if (state->undo.count != 0)
        state->undo.last().sealed = true;
}

void prUndoHistoryClear(PrUndoHistory* history) {
    History* state = static_cast<History*>(history);
    clearSteps(state->undo);
    clearSteps(state->redo);
}
