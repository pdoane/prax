// Forma's trace: the steps that an agent takes, each a line that says what it does, as "Ran the tests", how it went,
// and what it found, which may open into its detail, or open a link, a dialog or a sheet.

#pragma once

#include "pr/forma.h"
#include "pr/icon.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// How a step went: done, under way, failed, or not begun, as a step of a plan. A line's title says it too, in its
// tense, as "Ran the tests", "Running the tests", "Failed to run the tests" or "Run the tests", since its color and its
// motion do not reach every reader.
enum {
    PrFormaTraceStatus_Done,
    PrFormaTraceStatus_Running,
    PrFormaTraceStatus_Error,
    PrFormaTraceStatus_Pending,
};
typedef uint8_t PrFormaTraceStatus;

// A trace: its key, and its name, which a reader of the screen hears.
typedef struct PrFormaTrace {
    PrUiKey key;
    PrStringView name;
} PrFormaTrace;

// Creates a trace, a list of the lines that the caller creates in it, and returns it.
PrLayoutNode prFormaTrace(PrUiBuilder* builder, PrLayoutNode parent, PrFormaTrace trace);

// A line of a trace: its key, its title, a sentence on one line, what follows it, as a count, a time or the lines that
// a change adds and removes, the icon before it, which says what the step does, or none, how the step went, whether it
// is open, for a line that opens into its detail, or none, and whether it is a control that the user activates
// (prFormaActivated), as one that opens a link, a dialog or a sheet.
typedef struct PrFormaTraceLine {
    PrUiKey key;
    PrStringView title;
    PrStringView description;
    PrIconKind icon;
    PrFormaTraceStatus status;
    bool* PR_NULLABLE open;
    bool pressable;
} PrFormaTraceLine;

// Creates a line in `trace`, and returns it. A line under way shows a spinner in place of its icon and pulses its
// title, and a failed one shows the danger color. A line that opens is a button that opens and closes it, with a
// chevron after its text that points down while it is open.
PrLayoutNode prFormaTraceLine(PrUiBuilder* builder, PrLayoutNode trace, PrFormaTraceLine line);

// Creates the detail of the open `line`, below it and in line with its text, and returns it, where the caller creates
// what the step did, as its output, or a trace of the steps within it.
PrLayoutNode prFormaTraceDetail(PrUiBuilder* builder, PrLayoutNode line);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
