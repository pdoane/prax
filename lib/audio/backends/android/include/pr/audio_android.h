// The AAudio output.

#pragma once

#include "pr/audio.h"
#include "pr/base.h"
#include "pr/clock.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates an output for sounds of `usage` on the device that the system routes them to, in shared mode, whose time is
// on `clock`, which must outlive it. The system converts `format` to the device's own. The output follows the route as
// it changes, as when headphones are plugged in, and while the system has no device, it renders on in real time,
// unheard. Media plays through a long buffer, which saves power, and other usages through one as short as the device
// plays without gaps. Returns null if the system has no output or refuses the format.
PrAudioOutput* PR_NULLABLE prAudioAndroidCreate(PrAudioFormat format, PrAudioUsage usage, const PrClock* clock);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
