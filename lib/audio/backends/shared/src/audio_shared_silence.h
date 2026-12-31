// What the outputs do while the system has no device: they render in real time and drop the samples, so that what plays
// goes on, and is heard from where it is once there is a device.

#pragma once

#include "pr/audio.h"
#include "pr/base.h"
#include "pr/clock.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The time between the renders of an output without a device, in milliseconds.
constexpr double kAudioSharedSilentWait = 10;

// A time without a device: when it began, and the frames rendered since.
struct AudioSharedSilence {
    PrClockTime started;
    uint64_t rendered;
};

// Renders the frames that are due by `now`, and drops them.
void audioSharedSilenceRender(AudioSharedSilence* silence, PrClockTime now, PrAudioFormat format, PrAudioRenderFn render,
    void* PR_NULLABLE context);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
