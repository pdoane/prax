// The Android backend's lifecycle without the platform: the machine of android_lifecycle.cpp, driven through the orders
// in which Android moves an activity, against the invariants of AndroidLifecycle.tla.

#include "pr/array.h"

#include "app/backends/android/src/android_lifecycle.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// Applies the commands in order, and returns the effects of the last.
template <uint32_t N>
AndroidLifecycleEffects applyAll(AndroidLifecycle& state, const AndroidCommand (&commands)[N]) {
    AndroidLifecycleEffects effects{};
    for (uint32_t i = 0; i < N; ++i)
        effects = androidLifecycleApply(state, commands[i]);
    return effects;
}

// Whether the platform may send `command` in `state`: the guard of the action of the same name in AndroidLifecycle.tla.
bool allowed(const AndroidLifecycle& state, AndroidCommand command) {
    switch (command) {
        case AndroidCommand_Start: return state.activity == AndroidActivity_Created;
        case AndroidCommand_Resume: return state.activity == AndroidActivity_Started;
        case AndroidCommand_Pause: return state.activity == AndroidActivity_Resumed;
        case AndroidCommand_Stop: return state.activity == AndroidActivity_Started;
        case AndroidCommand_Destroy: return state.activity == AndroidActivity_Created;
        case AndroidCommand_InitWindow: return !state.window && state.activity != AndroidActivity_Destroyed;
        case AndroidCommand_TermWindow: return state.window;
        case AndroidCommand_GainedFocus: return !state.focus && state.activity != AndroidActivity_Destroyed;
        case AndroidCommand_LostFocus: return state.focus;
        case AndroidCommand_RequestFrame: return state.running && !state.wanted;
        case AndroidCommand_Vsync: return state.running && state.scheduled;
        case AndroidCommand_RunStop: return state.running;
        default: return false;
    }
}

// The state packed in an integer, to tell the states apart.
uint32_t keyOf(const AndroidLifecycle& state) {
    uint32_t key = state.activity;
    key = key * 4 + state.reported;
    const bool flags[] = {state.window, state.focus, state.running, state.surface, state.wanted, state.scheduled};
    for (bool flag : flags)
        key = key * 2 + (flag ? 1 : 0);
    return key;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the Android lifecycle starts in the background, running, without a window or a frame") {
    AndroidLifecycle state = androidLifecycleStart();
    CHECK(state.activity == AndroidActivity_Created);
    CHECK(state.running);
    CHECK(state.reported == PrAppLifecycle_Background);
    CHECK((!state.window && !state.surface && !state.wanted && !state.scheduled));
}

TEST_CASE("the Android lifecycle is Active only while the activity is resumed and has the focus") {
    AndroidLifecycle state = androidLifecycleStart();
    AndroidLifecycleEffects effects = androidLifecycleApply(state, AndroidCommand_Start);
    CHECK(effects.lifecycleChanged);
    CHECK(state.reported == PrAppLifecycle_Inactive);
    effects = androidLifecycleApply(state, AndroidCommand_Resume);
    CHECK(!effects.lifecycleChanged);
    CHECK(state.reported == PrAppLifecycle_Inactive);
    effects = androidLifecycleApply(state, AndroidCommand_GainedFocus);
    CHECK(effects.lifecycleChanged);
    CHECK(state.reported == PrAppLifecycle_Active);
    // The notification shade takes the focus without a pause.
    effects = androidLifecycleApply(state, AndroidCommand_LostFocus);
    CHECK(effects.lifecycleChanged);
    CHECK(state.reported == PrAppLifecycle_Inactive);
    CHECK(state.activity == AndroidActivity_Resumed);
    applyAll(state, {AndroidCommand_GainedFocus, AndroidCommand_Pause});
    CHECK(state.reported == PrAppLifecycle_Inactive);
    androidLifecycleApply(state, AndroidCommand_Stop);
    CHECK(state.reported == PrAppLifecycle_Background);
}

TEST_CASE("the Android surface is handed out only while the activity has a window, also while it is resumed") {
    AndroidLifecycle state = androidLifecycleStart();
    applyAll(state, {AndroidCommand_Start, AndroidCommand_Resume, AndroidCommand_GainedFocus});
    CHECK(!state.surface);
    AndroidLifecycleEffects effects = androidLifecycleApply(state, AndroidCommand_InitWindow);
    CHECK(state.surface);
    CHECK(effects.scheduleFrame);
    androidLifecycleApply(state, AndroidCommand_TermWindow);
    CHECK(!state.surface);
    CHECK(state.activity == AndroidActivity_Resumed);
    CHECK(state.reported == PrAppLifecycle_Active);
}

TEST_CASE("an Android frame waits for a window, and the refresh of a frame the window's loss unscheduled runs nothing") {
    AndroidLifecycle state = androidLifecycleStart();
    AndroidLifecycleEffects effects = androidLifecycleApply(state, AndroidCommand_RequestFrame);
    CHECK(state.wanted);
    CHECK(!state.scheduled);
    CHECK(!effects.scheduleFrame);
    effects = androidLifecycleApply(state, AndroidCommand_Vsync);
    CHECK(!effects.runFrame);
    effects = androidLifecycleApply(state, AndroidCommand_InitWindow);
    CHECK(effects.scheduleFrame);
    androidLifecycleApply(state, AndroidCommand_TermWindow);
    CHECK(!state.scheduled);
    CHECK(state.wanted);
    effects = androidLifecycleApply(state, AndroidCommand_Vsync);
    CHECK(!effects.runFrame);
    effects = androidLifecycleApply(state, AndroidCommand_InitWindow);
    CHECK(effects.scheduleFrame);
    effects = androidLifecycleApply(state, AndroidCommand_Vsync);
    CHECK(effects.runFrame);
    CHECK((!state.wanted && !state.scheduled));
    effects = androidLifecycleApply(state, AndroidCommand_RequestFrame);
    CHECK(effects.scheduleFrame);
}

TEST_CASE("an Android insets change requests a frame, which waits while the activity has no window, and comes with one") {
    // The activity reports its insets and its keyboard from Java at any time, also before its first window and in the
    // background after its window went, and the backend requests a frame for each change.
    AndroidLifecycle state = androidLifecycleStart();
    AndroidLifecycleEffects effects = androidLifecycleApply(state, AndroidCommand_RequestFrame);
    CHECK(state.wanted);
    CHECK(!state.scheduled);
    CHECK(!effects.scheduleFrame);
    CHECK(!effects.runFrame);
    const AndroidCommand shown[] = {AndroidCommand_Start, AndroidCommand_Resume};
    effects = applyAll(state, shown);
    CHECK(!effects.scheduleFrame);
    // The first window's first frame reports the insets.
    effects = androidLifecycleApply(state, AndroidCommand_InitWindow);
    CHECK(effects.scheduleFrame);
    effects = androidLifecycleApply(state, AndroidCommand_Vsync);
    CHECK(effects.runFrame);
    CHECK(!state.wanted);

    // In the background, after the window went, a change asks for nothing that the lifecycle's change did not.
    const AndroidCommand hidden[] = {AndroidCommand_Pause, AndroidCommand_Stop, AndroidCommand_TermWindow};
    applyAll(state, hidden);
    REQUIRE(!state.window);
    effects = androidLifecycleApply(state, AndroidCommand_RequestFrame);
    CHECK(state.wanted);
    CHECK(!state.scheduled);
    CHECK(!effects.scheduleFrame);
    CHECK(!effects.runFrame);
    // The activity comes back with a new window, whose first frame reports the latest insets.
    const AndroidCommand back[] = {AndroidCommand_Start, AndroidCommand_Resume};
    applyAll(state, back);
    effects = androidLifecycleApply(state, AndroidCommand_InitWindow);
    CHECK(effects.scheduleFrame);
    effects = androidLifecycleApply(state, AndroidCommand_Vsync);
    CHECK(effects.runFrame);
    CHECK(!state.wanted);
}

TEST_CASE("the destruction of the Android activity requests the window's close once, and ends the run") {
    AndroidLifecycle state = androidLifecycleStart();
    applyAll(state, {AndroidCommand_Start, AndroidCommand_InitWindow, AndroidCommand_Stop});
    AndroidLifecycleEffects effects = androidLifecycleApply(state, AndroidCommand_Destroy);
    CHECK(effects.closeRequested);
    CHECK(!effects.lifecycleChanged);
    CHECK(!state.running);
    CHECK(!state.surface);
    CHECK(!state.scheduled);
    effects = androidLifecycleApply(state, AndroidCommand_TermWindow);
    CHECK(!effects.closeRequested);
    CHECK(!effects.scheduleFrame);
}

TEST_CASE("stopping the Android run hands back the surface and unschedules the frame, without a close request") {
    AndroidLifecycle state = androidLifecycleStart();
    applyAll(state, {AndroidCommand_Start, AndroidCommand_Resume, AndroidCommand_InitWindow});
    AndroidLifecycleEffects effects = androidLifecycleApply(state, AndroidCommand_RunStop);
    CHECK(!effects.closeRequested);
    CHECK((!state.running && !state.surface && !state.wanted && !state.scheduled));
    CHECK(state.reported == PrAppLifecycle_Background);
    effects = androidLifecycleApply(state, AndroidCommand_Destroy);
    CHECK(!effects.closeRequested);
}

// The same state space as AndroidLifecycle.cfg checks with TLC: every state that the platform's orders reach from the
// start, with the model's invariants checked at each, and the count of distinct states that TLC reports.
TEST_CASE("every Android lifecycle state that the platform reaches keeps the invariants of AndroidLifecycle.tla") {
    Array<AndroidLifecycle> states;
    Array<uint32_t> keys;
    states.push(androidLifecycleStart());
    keys.push(keyOf(states[0]));
    for (uint32_t next = 0; next < states.count(); ++next) {
        for (AndroidCommand command = 0; command < AndroidCommand_Count; ++command) {
            if (!allowed(states[next], command))
                continue;
            AndroidLifecycle state = states[next];
            AndroidLifecycleEffects effects = androidLifecycleApply(state, command);
            // SurfaceOnlyWithWindow, NoFrameWithoutWindow, ReportedMatchesPlatform and WantedIsScheduled.
            CHECK((!state.surface || state.window));
            CHECK((!state.scheduled || state.window));
            CHECK((!effects.runFrame || state.window));
            if (state.running)
                CHECK(state.reported == androidLifecycleOf(state.activity, state.focus));
            CHECK((!(state.running && state.wanted && state.window) || state.scheduled));
            // A frame is scheduled with the choreographer only once, until it runs.
            CHECK((!effects.scheduleFrame || state.scheduled));
            if (!keys.contains(keyOf(state))) {
                keys.push(keyOf(state));
                states.push(state);
            }
        }
    }
    // TLC on AndroidLifecycle.cfg: "40 distinct states found".
    CHECK(states.count() == 40);
}
