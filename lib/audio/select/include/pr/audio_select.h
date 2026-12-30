// The selector for lib/audio's backends: it reports which audio output backends the build includes, and creates an
// output with a chosen backend. Only programs link it, because a library never creates a backend.

#pragma once

#include "pr/audio.h"
#include "pr/backend.h"
#include "pr/base.h"
#include "pr/clock.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The audio output backends. Default uses the backend that the PR_BACKEND_AUDIO environment variable names
// (pr/backend.h), or, if the variable is unset or empty, the first backend that the build includes.
enum {
    PrAudioOutputBackend_Default,
    PrAudioOutputBackend_Apple,     // Core Audio
    PrAudioOutputBackend_Windows,   // WASAPI
    PrAudioOutputBackend_Android,   // AAudio
    PrAudioOutputBackend_Pulse,     // PulseAudio
    PrAudioOutputBackend_Memory,    // keeps the samples in memory
    PrAudioOutputBackend_Count,
};
typedef uint8_t PrAudioOutputBackend;

// Returns the descriptor of the audio output backends (pr/backend.h), which names them and says which the build
// includes.
const PrBackendInterface* prAudioOutputSelectInterface(void);

// Creates an audio output of `format` for sounds of `usage` with `backend`, whose time is on `clock`, which must
// outlive it. Returns null if the build does not include the backend, or if the backend fails to start, as it does on a
// system without an output device.
PrAudioOutput* PR_NULLABLE prAudioOutputCreate(PrAudioOutputBackend backend, PrAudioFormat format, PrAudioUsage usage,
    const PrClock* clock);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
