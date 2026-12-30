// What the outputs do while the system has no device (audio_shared_silence.h).

#include "audio/backends/shared/src/audio_shared_silence.h"

namespace pr_impl {

namespace {

// The most frames of a render whose samples are dropped.
constexpr uint32_t kSilentFrames = 1024;

} // namespace

void audioSharedSilenceRender(AudioSharedSilence* silence, PrClockTime now, PrAudioFormat format, PrAudioRenderFn render,
        void* PR_NULLABLE context) {
    float samples[kSilentFrames * kPrAudioMaxChannels];
    uint64_t due = uint64_t((now - silence->started) / 1000 * format.sampleRate);
    while (silence->rendered < due) {
        uint64_t left = due - silence->rendered;
        uint32_t frames = left < kSilentFrames ? uint32_t(left) : kSilentFrames;
        render(context, samples, frames);
        silence->rendered += frames;
    }
}

} // namespace pr_impl
