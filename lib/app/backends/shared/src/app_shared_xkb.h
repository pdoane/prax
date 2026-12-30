// The keyboard of the Linux backends: xkbcommon's keymap and state, which X11 and Wayland both describe the keyboard
// with, and the translation of a key's evdev code into what lib/app reports.

#pragma once

#include "pr/app.h"
#include "pr/base.h"
#include "pr/raw_string.h"

#include <xkbcommon/xkbcommon-compose.h>
#include <xkbcommon/xkbcommon.h>

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// What a key's press or release reports: its code, its meaning, the text that it types as PrAppKeyboardEvent says, and
// the text that its press commits, through the compose table where the key ends a sequence. `dead` is true for a dead
// key, which commits nothing until the key that it combines with.
struct AppLinuxKey {
    PrAppKeyCode code;
    PrAppKey key;
    bool dead;
    bool composing;             // the key continues a compose sequence, which commits nothing yet
    char text[32];              // NUL-terminated
    char committed[32];         // NUL-terminated
};

// The keyboard: the context that keymaps are made in, the keymap and its state, a second state without the modifiers
// that PrAppKeyboardEvent::text ignores, the compose table of the user's locale, and the label of each key code in the
// current layout, which a query computes once. A keymap change resets the labels.
struct AppLinuxKeyboard {
    xkb_context* PR_NULLABLE context;
    xkb_keymap* PR_NULLABLE keymap;
    xkb_state* PR_NULLABLE state;
    xkb_state* PR_NULLABLE textState;
    xkb_compose_table* PR_NULLABLE composeTable;
    xkb_compose_state* PR_NULLABLE compose;
    xkb_mod_index_t shift;
    xkb_mod_index_t control;
    xkb_mod_index_t alt;
    xkb_mod_index_t super;
    xkb_mod_index_t caps;
    mutable PrRawString labels[PrAppKeyCode_Count];
    mutable bool labeled[PrAppKeyCode_Count];
};

// Makes the keyboard's context and the compose table of the user's locale, or frees the keyboard.
void appLinuxKeyboardInit(AppLinuxKeyboard& keyboard);
void appLinuxKeyboardReset(AppLinuxKeyboard& keyboard);

// Replaces the keymap and its state, which the keyboard takes, as the system reports a new one. Null leaves the
// keyboard without a keymap, whose keys report codes alone.
void appLinuxKeyboardSetKeymap(AppLinuxKeyboard& keyboard, xkb_keymap* PR_NULLABLE keymap, xkb_state* PR_NULLABLE state);

// Sets the state's modifiers and layout, as the system reports them.
void appLinuxKeyboardUpdateMask(AppLinuxKeyboard& keyboard, uint32_t depressed, uint32_t latched, uint32_t locked,
    uint32_t group);

// Updates the state for a key's press or release, for a system that reports keys without the modifiers, as X11's core
// events do once XKB tracks the state. `code` is the evdev code.
void appLinuxKeyboardUpdateKey(AppLinuxKeyboard& keyboard, uint32_t code, bool pressed);

// Returns the modifiers that the state holds.
PrAppModifierFlags appLinuxKeyboardModifiers(const AppLinuxKeyboard& keyboard);

// Translates the press or release of the key with evdev code `code`. A press feeds the compose sequence.
AppLinuxKey appLinuxKeyboardKey(AppLinuxKeyboard& keyboard, uint32_t code, bool pressed);

// Returns true if the key with evdev code `code` repeats while it is held, as the keymap says.
bool appLinuxKeyboardRepeats(const AppLinuxKeyboard& keyboard, uint32_t code);

// Returns the label of a key code in the current layout (prAppKeyCodeLabel).
PrStringView appLinuxKeyboardLabel(const AppLinuxKeyboard& keyboard, PrAppKeyCode code);

// Forgets the labels, as the layout changes, and returns true if the state's layout is not `layout`, which it then
// writes, as a caller that tracks the layout asks.
bool appLinuxKeyboardLayoutChanged(AppLinuxKeyboard& keyboard, uint32_t* layout);

// Returns the key code of an evdev code, or Unidentified, and back, or zero for a code that evdev does not have.
PrAppKeyCode appLinuxKeyCodeOfEvdev(uint32_t code);
uint32_t appLinuxEvdevOfKeyCode(PrAppKeyCode code);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
