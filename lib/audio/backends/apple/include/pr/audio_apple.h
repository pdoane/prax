// The Core Audio output.

#pragma once

#include "pr/audio.h"
#include "pr/base.h"
#include "pr/clock.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates an output on the system's default device, which follows the default as the user changes it, and whose time is
// on `clock`, which must outlive it. The system converts `format` to the device's own. Returns null if the system has
// no output unit.
PrAudioOutput* PR_NULLABLE prAudioAppleCreate(PrAudioFormat format, const PrClock* clock);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
