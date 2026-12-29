// Forma's message scroller: the transcript of a conversation, which scrolls, and follows its end as messages arrive
// while the user reads there. A scroller that virtualizes holds a history past counting, as it creates only the rows
// near what it shows (prFormaVirtualList).

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A message scroller: its key, its name, which a reader of the screen hears, whether a message is under way, as a reply
// that streams in, whose announcement waits until it is done, whether it virtualizes, and for one that does, about how
// tall each row is, or 0 for a short message's height.
typedef struct PrFormaMessageScroller {
    PrUiKey key;
    PrStringView name;
    bool busy;
    bool virtualized;
    float rowSize;                  // px
} PrFormaMessageScroller;

// Creates a message scroller, which fills the room that its parent gives it, and returns its transcript, a column of
// rows (prFormaMessageScrollerRow), where the caller creates messages (prFormaMessage) and markers (prFormaMarker),
// each of which a reader of the screen hears as it is added. The caller of a scroller that virtualizes creates the rows
// of its window. A short transcript starts at the top. The scroller opens at its end, and while it is at its end, it
// follows as rows arrive and grow. Away from its end, what it shows holds still as rows arrive and grow, and a button
// over it scrolls back to the end, where it follows again. Rows added above what it shows, as older messages that load,
// leave what it shows in place. Tab reaches it while it scrolls, and the keys that scroll scroll it.
PrLayoutNode prFormaMessageScroller(PrUiBuilder* builder, PrLayoutNode parent, PrFormaMessageScroller scroller);

// Scrolls the scroller of `transcript` to its end, as `behavior` says, where it follows its end again, as a scroller
// does once the user sends a message. A scroller that virtualizes goes there at once.
void prFormaMessageScrollerScrollToEnd(PrUiBuilder* builder, PrLayoutNode transcript, PrUiScrollBehavior behavior);

// A row of a message scroller: its key, which is not zero, and its index among the transcript's rows, which a scroller
// that virtualizes places it by.
typedef struct PrFormaMessageScrollerRow {
    PrUiKey key;
    uint32_t index;
} PrFormaMessageScrollerRow;

// Creates a row of `transcript`, where the caller creates a message or a marker, and returns it. The rows are spaced
// apart.
PrLayoutNode prFormaMessageScrollerRow(PrUiBuilder* builder, PrLayoutNode transcript, PrFormaMessageScrollerRow row);

// Creates the row at the start of `transcript`, before its first message, and returns it, where the caller creates the
// control that loads older messages. What the scroller shows holds still by its messages and not by this row, so that
// the messages that load go above what it shows.
PrLayoutNode prFormaMessageScrollerHistory(PrUiBuilder* builder, PrLayoutNode transcript, PrUiKey key);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
