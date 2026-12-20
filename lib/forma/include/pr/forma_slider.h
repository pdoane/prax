// Forma's slider: a number in a range, which the user drags or steps.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The number that a slider shows and changes: its key, the number, which the slider reads and writes in the call that
// creates it, its range, the step that it moves by, or zero for a hundredth of the range, its name, and whether it is
// disabled.
typedef struct PrFormaSlider {
    PrUiKey key;
    float* value;
    float min;
    float max;
    float step;
    PrStringView label;
    bool disabled;
} PrFormaSlider;

// Creates a slider, as wide as its parent gives it. A press on the track moves the thumb there, and a drag moves it
// along. Up and the arrow toward the inline end step the number up, Down and the other arrow step it down, Page Up and
// Page Down by ten steps, and Home and End go to either end of the range. Each press or drag is one edit gesture
// (prUiEdit).
PrLayoutNode prFormaSlider(PrUiBuilder* builder, PrLayoutNode parent, PrFormaSlider slider);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
