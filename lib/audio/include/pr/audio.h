// Audio: outputs that play sound on a device.
//
// An output pulls interleaved 32-bit float samples from a render function. A device's output calls that function on a
// real-time thread of its own, so the function must not wait on a lock or allocate. An output that its host paces
// (prAudioOutputIsHostPaced) calls it on the host's thread instead, where it may wait.

#pragma once

#include "pr/base.h"
#include "pr/clock.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The most channels that an output plays.
enum { kPrAudioMaxChannels = 8 };

// The layout of interleaved samples.
typedef struct PrAudioFormat {
    uint32_t sampleRate;    // frames per second
    uint32_t channels;      // samples per frame, at most kPrAudioMaxChannels
} PrAudioFormat;

// What an output's sounds are. A system that gives kinds of sound their own volumes, as Android does, plays each at its
// own, and others play every usage alike.
enum {
    PrAudioUsage_Media,         // music, and the sound of movies
    PrAudioUsage_Game,          // a game's sounds and music
    PrAudioUsage_Interface,     // the clicks and chimes of an interface, which a silenced phone does not play
};
typedef uint8_t PrAudioUsage;

// Writes `frames` frames to `samples`. Called on the output's thread.
typedef void (*PrAudioRenderFn)(void* PR_NULLABLE context, float* samples, uint32_t frames);

// A device that plays sound. Each backend provides its own constructor.
typedef struct PrAudioOutput PrAudioOutput;

// Frees the output, which stops it first.
void prAudioOutputDestroy(PrAudioOutput* PR_NULLABLE output);

// The layout of the samples that the output plays.
PrAudioFormat prAudioOutputFormat(const PrAudioOutput* output);

// Starts calling `render`. The output must be stopped. Returns false if the device does not start.
bool prAudioOutputStart(PrAudioOutput* output, PrAudioRenderFn render, void* PR_NULLABLE context);

// Stops calling the render function, and returns once no call is running. An output that is stopped may start again.
void prAudioOutputStop(PrAudioOutput* output);

// The time between a render call and the moment that its first sample is heard, in seconds. It changes as the output
// moves from one device to another, and as a device that is measured starts to play. A render may ask for it.
double prAudioOutputLatency(PrAudioOutput* output);

// The time of the output, on the clock that it was created with: the clock's time now, or for an output that its host
// paces, the time up to which it has played. During a render, the render's first frame is heard at this time plus the
// output's latency.
PrClockTime prAudioOutputNow(const PrAudioOutput* output);

// Returns true if the output renders on its host's thread as the host advances it, rather than in real time on a thread
// of its own. A render of such an output may wait for what it plays, so what it renders does not depend on how fast its
// sources are produced.
bool prAudioOutputIsHostPaced(const PrAudioOutput* output);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
