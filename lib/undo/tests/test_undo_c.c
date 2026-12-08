#include "pr/undo.h"

int prTestUndoCApi(void);

// The public header compiled as C. An empty history has nothing to undo, and destroying nothing does nothing.
int prTestUndoCApi(void) {
    PrUndoHistory* history = prUndoHistoryCreate();
    int result = prUndoHistoryCanUndo(history) || prUndoHistoryUndo(history, NULL);
    prUndoHistoryDestroy(history);
    prUndoHistoryDestroy(NULL);
    return result;
}
