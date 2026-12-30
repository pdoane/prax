// The X11 backend's input: the keyboard through XKB, global hotkeys, the pointer's buttons, motion and crossings, the
// keyboard's focus, the cursors, the pointer's modes, and a custom title bar's regions.

#pragma once

#include "app/backends/x11/src/app_x11.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Sets up XInput2, and reads the pointers' scroll axes.
void x11PointerStart(X11App* app);

// Asks for a window's pointer events through XInput2, where the server has it.
void x11SelectPointer(X11App* app, xcb_window_t window);

// Handles an XInput2 event: a button, a motion with its scroll axes' steps, or a change of a device's classes.
void x11InputEvent(X11App* app, const xcb_ge_generic_event_t* event);

// Sets up XKB, reads the keymap, and asks for its changes.
void x11KeyboardStart(X11App* app);

// Handles an XKB event, a key, a button, a motion, a crossing and a change of focus.
void x11XkbEvent(X11App* app, const xcb_generic_event_t* event);
void x11KeyEvent(X11App* app, const xcb_key_press_event_t* event, bool pressed);
void x11ButtonEvent(X11App* app, const xcb_button_press_event_t* event, bool pressed);
void x11MotionEvent(X11App* app, const xcb_motion_notify_event_t* event);
void x11CrossingEvent(X11App* app, const xcb_enter_notify_event_t* event, bool entered);
void x11FocusEvent(X11App* app, const xcb_focus_in_event_t* event, bool focused);

// Global hotkeys (pr/app_input.h). `x11HotkeysReset` unregisters them all, as the run ends.
PrStatus x11HotkeyRegister(PrApp* base, PrAppHotkey hotkey, uint64_t tag);
void x11HotkeyUnregister(PrApp* base, uint64_t tag);
void x11HotkeysReset(X11App* app);

// Shows a cursor over the window, and frees the cursors.
void x11ApplyCursor(AppLinuxWindow* base, PrAppCursor shape);
void x11CursorsReset(X11App* app);

// The pointer mode's functions of a window's function table.
void x11SetPointerMode(PrAppWindow* base, PrAppPointerMode mode);
PrAppPointerMode x11PointerMode(const PrAppWindow* base);

// Releases the pointer's grab of the window, as it loses the keyboard or closes.
void x11Ungrab(X11Window* window);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
