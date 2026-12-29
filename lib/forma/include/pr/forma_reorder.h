// Rows that the user drags into another order.

#pragma once

#include "pr/base.h"
#include "pr/forma.h"
#include "pr/ui_builder.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The index that prFormaReorder returns for none.
PR_CONSTANT uint32_t kPrFormaReorderNone = UINT32_MAX;

// A row's place: the list that it is of, which is not zero and which rows dragged from other lists do not go to, and
// its index in that list.
typedef struct PrFormaReorder {
    uint64_t list;
    uint32_t index;
} PrFormaReorder;

// Makes `row`, an element of the current round, one that the user drags to the place of another row of its list. It
// fades while it is dragged, and a line at an edge of the row under the pointer says where it would go. Returns the
// index of the row that was dropped on this one, which the caller moves to this one's index, or kPrFormaReorderNone. A
// drag needs a pointer, so the caller has another way too, as by Alt and the arrow keys.
uint32_t prFormaReorder(PrUiBuilder* builder, PrLayoutNode row, PrFormaReorder place);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
