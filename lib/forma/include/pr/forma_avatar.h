// Forma's avatar: a person or a thing, shown by the initials of its name.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Who an avatar shows: its key, the name, whose first letters it shows and a reader of the screen hears, its size, and
// its tone.
typedef struct PrFormaAvatar {
    PrUiKey key;
    PrStringView name;
    PrFormaSize size;
    PrFormaTone tone;
} PrFormaAvatar;

// Creates an avatar, a circle of the initials of the name's first two words.
PrLayoutNode prFormaAvatar(PrUiBuilder* builder, PrLayoutNode parent, PrFormaAvatar avatar);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
