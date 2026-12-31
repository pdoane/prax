// The WASAPI output.

#pragma once

#include "pr/audio.h"
#include "pr/base.h"
#include "pr/clock.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates an output on the system's default device in shared mode, whose time is on `clock`, which must outlive it. The
// system converts `format` to the device's own. The output follows the default device as it changes, and while the
// system has none, it renders on in real time, unheard. Returns null if the system has no output device.
PrAudioOutput* PR_NULLABLE prAudioWindowsCreate(PrAudioFormat format, const PrClock* clock);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
