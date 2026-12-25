// The AAudio output, Android's.

#pragma once

#include "pr/audio.h"
#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates an output on the system's default device, in shared mode at low latency. Its stream is a sonification's
// (AAUDIO_USAGE_ASSISTANCE_SONIFICATION, AAUDIO_CONTENT_TYPE_SONIFICATION), as a keyboard's clicks are: it mixes with
// what other apps play, and follows the ringer's volume and silent mode. The system converts `format` to the device's
// own. A stream that its device leaves (headphones plugged in or out) is opened again on the new default device, and
// plays on if it was started. Returns null if the system has no output, or refuses `format`.
PrAudioOutput* PR_NULLABLE prAudioAAudioCreate(PrAudioFormat format);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
