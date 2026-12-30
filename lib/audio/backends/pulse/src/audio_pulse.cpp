// The PulseAudio output over the system's libpulse.

#include "pr/audio_pulse.h"

#include "audio/backends/pulse/src/pulse_api.h"
#include "audio/backends/pulse/src/pulse_output.h"

using namespace pr_impl;

PrAudioOutput* PR_NULLABLE prAudioPulseCreate(PrAudioFormat format, PrAudioUsage usage, const PrClock* clock) {
    const PulseApi* api = pulseApi();
    return api != nullptr ? pulseOutputCreate(api, format, usage, clock) : nullptr;
}
