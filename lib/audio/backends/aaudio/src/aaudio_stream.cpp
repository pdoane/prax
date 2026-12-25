// The AAudio output's decisions, without AAudio.

#include "audio/backends/aaudio/src/aaudio_stream.h"

namespace pr_impl {

AAudioRequest aaudioRequest(PrAudioFormat format) {
    return AAudioRequest{
        .sampleRate = int32_t(format.sampleRate),
        .channelCount = int32_t(format.channels),
        .format = kAAudioFormatPcmFloat,
        .sharingMode = kAAudioSharingModeShared,
        .performanceMode = kAAudioPerformanceModeLowLatency,
        .usage = kAAudioUsageAssistanceSonification,
        .contentType = kAAudioContentTypeSonification,
    };
}

PrAudioFormat aaudioOpenedFormat(int32_t sampleRate, int32_t channelCount, int32_t format) {
    if (format != kAAudioFormatPcmFloat || sampleRate <= 0 || channelCount <= 0 || channelCount > kPrAudioMaxChannels)
        return PrAudioFormat{};
    return PrAudioFormat{uint32_t(sampleRate), uint32_t(channelCount)};
}

int32_t aaudioBufferFrames(int32_t framesPerBurst, int32_t capacity) {
    if (framesPerBurst <= 0)
        return capacity;
    int32_t frames = framesPerBurst * 2;
    return capacity > 0 && frames > capacity ? capacity : frames;
}

double aaudioLatency(int32_t bufferFrames, int32_t sampleRate) {
    return sampleRate > 0 && bufferFrames > 0 ? double(bufferFrames) / sampleRate : 0;
}

bool aaudioShouldReopen(int32_t error, AAudioRun run) {
    return error == kAAudioErrorDisconnected && run.started && !run.stopping && !run.reopening;
}

} // namespace pr_impl
