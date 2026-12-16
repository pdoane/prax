// The memory audio output: keeps what it would play in memory, for a run without a device.

#pragma once

#include "pr/audio.h"
#include "pr/base.h"
#include "pr/clock.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// What sets the pace at which a memory output renders.
enum {
    PrAudioMemoryPace_System,   // a thread of its own renders at the pace of the output's clock
    PrAudioMemoryPace_Host,     // the host's thread renders as the host moves the output's clock (prAudioMemoryAdvance)
};
typedef uint8_t PrAudioMemoryPace;

// Creates an output on `clock`, which must outlive it, that renders at `pace` and appends what it renders to its
// samples. Its latency is zero. An output that the system paces renders as the clock moves. An output that its host
// paces renders as the host moves it on the clock (prAudioMemoryAdvance), and its time is the time up to which it has
// rendered, which starts at the clock's time when the output starts.
PrAudioOutput* prAudioMemoryCreate(PrAudioFormat format, PrAudioMemoryPace pace, const PrClock* clock);

// Renders, on the caller's thread, the frames of an output that its host paces that play until `time` on its clock,
// which does not move back while the output runs. A stopped output renders nothing. `output` must come from
// prAudioMemoryCreate with PrAudioMemoryPace_Host.
void prAudioMemoryAdvance(PrAudioOutput* output, PrClockTime time);

// The frames rendered so far, and their samples, valid until the output starts again or is destroyed. The output must
// be stopped. `output` must come from prAudioMemoryCreate.
uint64_t prAudioMemoryFrameCount(const PrAudioOutput* output);
const float* PR_NULLABLE prAudioMemorySamples(const PrAudioOutput* output);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
