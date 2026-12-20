// Forma's switch.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A setting that a switch shows and turns on or off: its key, the flag, which the switch reads and writes in the call
// that creates it, its label, and whether it is disabled.
typedef struct PrFormaSwitch {
    PrUiKey key;
    bool* value;
    PrStringView label;
    bool disabled;
} PrFormaSwitch;

// Creates a switch: a row of the switch and the label, which flips the flag when it is activated and reports the edit
// (prUiEdit). The knob slides along the track as the flag changes.
PrLayoutNode prFormaSwitch(PrUiBuilder* builder, PrLayoutNode parent, PrFormaSwitch toggle);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
