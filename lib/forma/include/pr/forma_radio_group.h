// Forma's radio group: a column of radio buttons, of which one is chosen.
//
// The caller creates the radios under the group. Each says whether it is the chosen one, and the caller asks each
// whether it was activated (prFormaActivated), so the caller's choice keeps its own type. A disabled group disables its
// radios.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A radio group: its key, its name, which a screen reader announces, and whether it is disabled.
typedef struct PrFormaRadioGroup {
    PrUiKey key;
    PrStringView name;
    bool disabled;
} PrFormaRadioGroup;

// Creates a radio group, and returns the node that its radios are created under.
PrLayoutNode prFormaRadioGroup(PrUiBuilder* builder, PrLayoutNode parent, PrFormaRadioGroup group);

// A radio: its key, its label, whether it is the chosen one, and whether it is disabled.
typedef struct PrFormaRadio {
    PrUiKey key;
    PrStringView label;
    bool selected;
    bool disabled;
} PrFormaRadio;

// Creates a radio in `group`, a node that prFormaRadioGroup returned: a row of the button and the label.
PrLayoutNode prFormaRadio(PrUiBuilder* builder, PrLayoutNode group, PrFormaRadio radio);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
