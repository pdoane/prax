// The lifecycle of the Android backend's activity (android_lifecycle.h). Each step is the action of the same name in
// AndroidLifecycle.tla, which checks the machine's invariants.

#include "app/backends/android/src/android_lifecycle.h"

namespace pr_impl {

namespace {

// Records a command of the glue, and settles what the backend makes of the platform's new state (Settle in the model).
// The run ends with the activity. A lifecycle that changes asks for a frame, since the window's activity follows it,
// and so does a new window, whose surface has never been drawn.
void settle(AndroidLifecycle& state, AndroidCommand command, AndroidLifecycleEffects& effects) {
    switch (command) {
        case AndroidCommand_Start: state.activity = AndroidActivity_Started; break;
        case AndroidCommand_Resume: state.activity = AndroidActivity_Resumed; break;
        case AndroidCommand_Pause: state.activity = AndroidActivity_Started; break;
        case AndroidCommand_Stop: state.activity = AndroidActivity_Created; break;
        case AndroidCommand_Destroy: state.activity = AndroidActivity_Destroyed; break;
        case AndroidCommand_InitWindow: state.window = true; break;
        case AndroidCommand_TermWindow: state.window = false; break;
        case AndroidCommand_GainedFocus: state.focus = true; break;
        case AndroidCommand_LostFocus: state.focus = false; break;
        default: break;
    }
    bool running = state.running && command != AndroidCommand_Destroy;
    effects.closeRequested = state.running && !running;
    PrAppLifecycle reported = PrAppLifecycle_Background;
    if (running)
        reported = androidLifecycleOf(state.activity, state.focus);
    effects.lifecycleChanged = running && reported != state.reported;
    bool wanted = running && (state.wanted || effects.lifecycleChanged || command == AndroidCommand_InitWindow);
    state.running = running;
    state.surface = running && state.window;
    state.reported = reported;
    state.wanted = wanted;
    state.scheduled = running && state.window && wanted;
}

} // namespace

AndroidLifecycle androidLifecycleStart() {
    AndroidLifecycle state{};
    state.activity = AndroidActivity_Created;
    state.running = true;
    state.reported = PrAppLifecycle_Background;
    return state;
}

PrAppLifecycle androidLifecycleOf(AndroidActivity activity, bool focus) {
    if (activity == AndroidActivity_Resumed && focus)
        return PrAppLifecycle_Active;
    if (activity == AndroidActivity_Started || activity == AndroidActivity_Resumed)
        return PrAppLifecycle_Inactive;
    return PrAppLifecycle_Background;
}

AndroidLifecycleEffects androidLifecycleApply(AndroidLifecycle& state, AndroidCommand command) {
    AndroidLifecycleEffects effects{};
    bool wasScheduled = state.scheduled;
    switch (command) {
        case AndroidCommand_RequestFrame:
            // A frame that the program asks for waits for a window, and is scheduled once one comes.
            if (state.running) {
                state.wanted = true;
                state.scheduled = state.scheduled || state.window;
            }
            break;
        case AndroidCommand_Vsync:
            // The refresh of a frame that the window's loss unscheduled runs nothing.
            if (state.running && state.scheduled) {
                state.scheduled = false;
                state.wanted = false;
                effects.runFrame = true;
            }
            break;
        case AndroidCommand_RunStop:
            state.running = false;
            state.surface = false;
            state.wanted = false;
            state.scheduled = false;
            state.reported = PrAppLifecycle_Background;
            break;
        default:
            settle(state, command, effects);
            break;
    }
    effects.scheduleFrame = state.scheduled && !wasScheduled;
    return effects;
}

} // namespace pr_impl
