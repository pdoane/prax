// The PulseAudio output, the Linux desktop's: it plays through PulseAudio, and through PipeWire by the server of
// PulseAudio's protocol that comes with it.

#pragma once

#include "pr/audio.h"
#include "pr/base.h"
#include "pr/clock.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates an output for sounds of `usage` on the sound server's default device, whose time is on `clock`, which must
// outlive it. The server converts `format` to the device's own, and moves the output as the user changes the default
// device or unplugs it. An output that loses the server connects again once there is one, and until then renders on in
// real time, unheard. The client library, libpulse, is loaded as the first output is created. Returns null if the
// system has no libpulse, no server that answers or no device, or if the server refuses `format`.
PrAudioOutput* PR_NULLABLE prAudioPulseCreate(PrAudioFormat format, PrAudioUsage usage, const PrClock* clock);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
