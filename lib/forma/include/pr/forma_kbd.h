// Forma's keyboard key: a key or a chord of keys, as a shortcut shows it.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// What a key cap shows: the key or the chord, as its text.
typedef struct PrFormaKbd {
    PrStringView keys;
} PrFormaKbd;

// Creates a key cap, which sits in a line of text.
PrLayoutNode prFormaKbd(PrUiBuilder* builder, PrLayoutNode parent, PrFormaKbd kbd);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
