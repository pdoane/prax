// Forma's skeleton: the shape of content that is still loading.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The shape that a skeleton stands for: its key, its width and height in px, where a width of zero fills its parent,
// and whether it is round, as an avatar is.
typedef struct PrFormaSkeleton {
    PrUiKey key;
    float width;
    float height;
    bool round;
} PrFormaSkeleton;

// Creates a skeleton, which pulses until the content replaces it. A reader of the screen passes over it.
PrLayoutNode prFormaSkeleton(PrUiBuilder* builder, PrLayoutNode parent, PrFormaSkeleton skeleton);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
