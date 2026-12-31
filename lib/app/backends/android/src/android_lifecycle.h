// The lifecycle of the Android backend's activity, as a state machine without the platform, so that a test drives it as
// AndroidLifecycle.tla does.
//
// native_app_glue reports the activity's state, its window and its focus as commands. The machine keeps what they say,
// and from it decides what the backend does: which lifecycle it reports, whether the window's surface exists, and when
// a frame runs. The model's variables are the machine's fields, its actions are AndroidCommand, and its invariants hold
// of every state that the machine reaches:
//
// - the surface is handed out only while the activity has a window;
// - a frame is scheduled, and runs, only while the activity has a window;
// - while the run lasts, the lifecycle reported is the one that the activity's state and its focus make.

#pragma once

#include "pr/app.h"
#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The activity's state. A paused activity is Started, as it was before it resumed, and a stopped one is Created, as it
// was before it started.
enum {
    AndroidActivity_Created,
    AndroidActivity_Started,
    AndroidActivity_Resumed,
    AndroidActivity_Destroyed,
};
typedef uint8_t AndroidActivity;

// What changes the machine: the glue's commands, and the backend's own requests. RequestFrame is the program's request
// of a frame, Vsync the display's refresh after the frame was scheduled, and RunStop the end of the run that the
// program asked for.
enum {
    AndroidCommand_Start,
    AndroidCommand_Resume,
    AndroidCommand_Pause,
    AndroidCommand_Stop,
    AndroidCommand_Destroy,
    AndroidCommand_InitWindow,
    AndroidCommand_TermWindow,
    AndroidCommand_GainedFocus,
    AndroidCommand_LostFocus,
    AndroidCommand_RequestFrame,
    AndroidCommand_Vsync,
    AndroidCommand_RunStop,
    AndroidCommand_Count,
};
typedef uint8_t AndroidCommand;

// The machine's state. The first three fields are the platform's, as its commands report them, and the rest are the
// backend's.
struct AndroidLifecycle {
    AndroidActivity activity;
    bool window;                // the activity has a native window
    bool focus;                 // the activity's window has the input focus
    bool running;               // the run lasts
    bool surface;               // the window's surface is handed out (prAppWindowSurface)
    bool wanted;                // a frame was requested, and has not run
    bool scheduled;             // a frame waits for the display's next refresh
    PrAppLifecycle reported;    // the lifecycle that the backend reports (prAppLifecycle)
};

// What the backend does after a command: deliver LifecycleChanged, ask the display for its next refresh, run the
// window's frame, or send the window CloseRequested, as the activity ends.
struct AndroidLifecycleEffects {
    bool lifecycleChanged;
    bool scheduleFrame;
    bool runFrame;
    bool closeRequested;
};

// Returns the state of a run that begins: the activity is created, without a window or focus.
AndroidLifecycle androidLifecycleStart();

// Returns the lifecycle of an activity in `activity` whose window has `focus` or not: Active once it is resumed and
// focused, Inactive while it is visible otherwise, and Background once it is stopped.
PrAppLifecycle androidLifecycleOf(AndroidActivity activity, bool focus);

// Applies `command` to the machine, and returns what the backend does for it. A command that does not apply, as a Vsync
// that comes after the window went, changes nothing.
AndroidLifecycleEffects androidLifecycleApply(AndroidLifecycle& state, AndroidCommand command);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
