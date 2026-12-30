// The PulseAudio output over any libpulse, for the tests, which stand in for the library and the server and run the
// output's thread themselves.

#pragma once

#include "pr/atomic.h"
#include "pr/audio.h"
#include "pr/audio_backend.h"
#include "pr/base.h"
#include "pr/clock.h"
#include "pr/thread.h"

#include "audio/backends/pulse/src/pulse_api.h"
#include "audio/backends/shared/src/audio_shared_silence.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The time that the output asks the server to play ahead, the device's own buffer included, in milliseconds: enough for
// a thread of ordinary priority to be late by a few of a game's frames without a gap.
constexpr uint32_t kPulseBufferMilliseconds = 40;

// How long the server has to answer while the output opens, and how long after it was lost the output tries it again.
constexpr double kPulseOpenMilliseconds = 2000;
constexpr double kPulseRetryMilliseconds = 500;

// The output. Everything of libpulse is the one thread's that has it at the time: the caller's while the output is
// stopped or starting, and the output's own while it runs. So nothing locks, and the only calls across threads are
// `stopping`, `latency` and the wake of the loop.
struct PulseOutput : PrAudioOutput {
    const PulseApi* api;
    PrAudioFormat format;
    PrAudioUsage usage;
    PrAudioRenderFn render;
    void* context;
    PrThread thread;
    bool running;
    Atomic<bool> stopping;
    Atomic<double> latency;             // seconds

    // The loop lives while the output is started, and the connection and its stream while the server has them.
    pa_mainloop* PR_NULLABLE loop;
    pa_context* PR_NULLABLE connection;
    pa_stream* PR_NULLABLE stream;
    PrClockTime lost;                   // when it last lost the server or failed to open, while it has no stream
    AudioSharedSilence silence;         // since it lost the server

    // The server's answer while the output opens: that it came, and that the server has a device.
    bool answered;
    bool hasDevice;
};

// Creates an output over `api`, as prAudioPulseCreate does over the system's.
PrAudioOutput* PR_NULLABLE pulseOutputCreate(const PulseApi* api, PrAudioFormat format, PrAudioUsage usage,
    const PrClock* clock);

// Opens the output for a start, on the caller's thread, and returns false if the server or its device is gone.
// `pulseOutputFinish` ends what it began.
bool pulseOutputBegin(PulseOutput* output, PrAudioRenderFn render, void* PR_NULLABLE context);

// Renders what the server wants, waits for what the server does next, and once the server is lost, renders unheard and
// connects again. The output's thread calls it until the output stops.
void pulseOutputStep(PulseOutput* output);

// Closes the stream, the connection and the loop.
void pulseOutputFinish(PulseOutput* output);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
