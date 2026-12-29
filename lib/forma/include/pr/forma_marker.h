// Forma's marker: a line of status or a note among content, as a step that runs, a note of the system in a
// conversation, or a date that separates one part of it from the next.

#pragma once

#include "pr/forma.h"
#include "pr/icon.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The look of a marker: a line of muted text, the same above a rule, or text centered between two rules, as a date that
// separates a conversation.
enum {
    PrFormaMarkerVariant_Plain,
    PrFormaMarkerVariant_Border,
    PrFormaMarkerVariant_Separator,
};
typedef uint8_t PrFormaMarkerVariant;

// A marker: its key, its text, the icon before its text, or none, its look, whether it is a status, which assistive
// technology announces as it changes, and whether what it says is under way, which shows a spinner in place of its icon
// and pulses its text.
typedef struct PrFormaMarker {
    PrUiKey key;
    PrStringView text;
    PrIconKind icon;
    PrFormaMarkerVariant variant;
    bool status;
    bool busy;
} PrFormaMarker;

// Creates a marker, as wide as its parent gives it, which a reader of the screen hears as a paragraph, or as a status,
// and returns it.
PrLayoutNode prFormaMarker(PrUiBuilder* builder, PrLayoutNode parent, PrFormaMarker marker);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
