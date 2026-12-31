// The pointers that a device has: a mouse, a touch screen, both or neither.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The pointers that the device has. `touchPoints` is the number of fingers that its touch screen tracks at once, or
// zero without one. `mouse` is true while a mouse, a trackpad or another device that moves a cursor is attached. A
// library gives fingers larger targets, and shows what a pointer reveals as it hovers in another way without one. A
// context compares pointers as bytes.
PR_NO_PADDING_BEGIN
typedef struct PrAppPointers {
    uint8_t touchPoints;
    bool mouse;
    PR_EQUALITY(PrAppPointers)
} PrAppPointers;
PR_NO_PADDING_END

// Returns the pointers of a computer with a mouse and no touch screen.
static inline PrAppPointers prAppPointersDefault(void) {
    PrAppPointers pointers = {0, true};
    return pointers;
}

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
