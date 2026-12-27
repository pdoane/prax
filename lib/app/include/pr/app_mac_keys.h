// The keys of a Mac keyboard, by their virtual key codes (kVK_ of Carbon's Events.h): how the AppKit backend reads a
// key event, and how a program that makes a Mac's key events, as a web view's input does, writes one.

#pragma once

#include "pr/app_input.h"
#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A key of a Mac keyboard: its virtual key code, the code of its position, and the key that it means if it types no
// character. A key that types a character means what the layout makes it, and has PrAppKey_Unknown.
typedef struct PrAppMacKey {
    uint16_t virtualKey;
    PrAppKeyCode code;
    PrAppKey key;
} PrAppMacKey;

// Returns the key whose virtual key code is `virtualKey`, or one with PrAppKeyCode_Unidentified and PrAppKey_Unknown.
PrAppMacKey prAppMacKeyOfVirtualKey(uint16_t virtualKey);

// Writes the virtual key code of the key at `code` to `out`, and returns true, or returns false if a Mac keyboard has
// no key there.
bool prAppMacVirtualKey(PrAppKeyCode code, uint16_t* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
